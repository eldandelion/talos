# Talos Roadmap — Planned Work & Design Notes

Status: planning draft (2026-12-16). Section 2's engine descriptor table and engine
packs under `src/engines/` are implemented (SDL remains a metadata-only descriptor);
the rest of this document is not implemented yet.
It captures three design discussions: a game-recipe/wrapper hub, engine modularization,
and version-tolerant game identification with optimal config resolution.

---

## 1. Game Recipe / Wrapper Hub

### Goal

Let users run Android games on Linux without building a wrapper per game: a UI/tool
identifies the APK and fetches the right configuration for it.

### Key distinction: two kinds of "wrapper"

| Kind | What it is | Cost / risk |
| --- | --- | --- |
| **Recipe** (data) | Sidecar INI: `[app]`, `[libraries]`, `[paths]`, `[jni.deny]`, `[jni.settings]`, `[jni.hooks]` (mostly from `--generate-config` tracing) | Plain text, auditable, no loader changes needed |
| **Wrapper** (code) | `talos-<game>` repo linking `talos::core`; C++ hooks (`on_register_jni`), binary patches (`on_modules_loaded`), input filters, extra CLI flags | Native armhf ELF tied to a specific Talos build / exported ABI; untrusted-code execution risk |

Most per-game work today is data, so the hub should be a **recipe registry first**.

### Phases

1. **Recipe catalog (data only)**
   - Index repo of per-game directories: `manifest.json` (identity + compatibility
     metadata, see section 3) + `game.ini`.
   - Client flow: pass `game.apk` → loader already parses manifest (package,
     activity, engine, version) → match against index → apply recipe.
   - Recipe cache under a user data dir, e.g. `~/.local/share/talos/recipes/<package>/`.
   - CLI surface: `--install-recipe` flag or a small separate `talos-hub` binary.
2. **Source-based wrappers**
   - Distribute wrapper *source* + build descriptor, built against the user's Talos
     install (CMake `FetchContent`/`add_subdirectory` already supported — "AUR-style").
   - Avoids ABI pinning of prebuilt binaries.
   - If prebuilts are ever offered: pin to an explicit `TALOS_ABI_VERSION` constant
     checked by the hub, and hash-pin per release.
3. **Launcher / GUI** on top of the same index (console-friendly UI).

### Design constraints

- **Validation is mandatory** even for INI: validate schema, constrain path fields
  (`default_lib_dir`, `[paths]`), verify checksums; signed index optional.
- **Trust boundary for native wrappers**: hash-pinned artifacts, show the user what
  is being installed; recipes are auditable, binaries are not.
- **Do not redistribute game payloads** (APKs, OBBs, assets). Recipes and hooks only.
- The hub lives in its own repository; client lives in Talos or beside it.

---

## 2. Engine Modularization (core vs. engine packs)

### Current state (as observed)

Layering is by OS subsystem (M1 loader/Bionic → M2 JNI → M3 graphics → M4 audio → M5
input). Engine support is a thin mode enum spread across that:

- Two parallel enums: `APK_ENGINE_*` (`include/loader/apk_inspect.h`) and
  `m2_runtime_mode_t` (`include/loader/m2_runtime.h`), mapped in
  `src/loader/talos_runtime.c` (~lines 291–296), overridable via INI `runtime_mode`.
- Engine code mostly lives in dedicated files under `src/jni/`:
  `android_cocos2dx_m2.cpp` (~700 lines) + `cocos_text_m2.cpp` (~480),
  `android_unity_m2.cpp` (~140), `native_activity_m2.cpp` (~290).
- Hardcoded seams in core:
  - Boot dispatch if/else chain in `jni_bridge_m2.cpp` (~404–410).
  - Default activity class chosen by mode in `jni_bridge_m2.cpp` (~203).
  - Mode branches inside `src/jni/android_framework_m2.cpp` (~1755, ~1780).
  - `m2_register_all_classes()` registers every engine's classes unconditionally.
  - SDL is detected in `talos_runtime.c` only to be rejected as "not yet supported".

Adding a fourth engine today touches ~5 core files, both enums, boot dispatch,
defaults, registration, and public headers (`m2_config_t`, `talos_game_profile_t`)
consumed by wrapper repositories.

### Proposal: static engine descriptor table

Follow the existing `egl_backend_desc_t` pattern (`include/graphics/egl_common.h`)
— static linkage, no dlopen plugins:

```c
typedef struct {
    const char *id;                 /* "unity", "cocos2dx", "native_activity", "sdl" */
    const char *default_activity;
    const char *const *default_libs;
    void (*register_classes)(jnivm::ENV *env);
    int  (*boot)(so_module *mods, size_t n, const m2_config_t *cfg, void *env, void *ud);
    void (*shutdown)(void);
    /* optional: on_frame_poll, extra detection markers */
} talos_engine_desc_t;
```

- One entry per engine in a lookup table (`talos_engine_find("cocos2dx")`),
  replacing if/else chains, default-activity ternaries, and framework mode checks.
- Engine files move under `src/engines/<name>/`.
- **Stays in core:** M1 loader/ABI, libjnivm VM + runtime state, hook/probe
  injection, generic Android framework classes, M3–M5, GC bridge.
- **Moves to engine pack:** boot sequence, engine JNI class registration, engine
  defaults (activity class, libs, display), engine-specific workarounds currently
  inside framework code.

### Benefits

- New engine = one directory + one descriptor entry; SDL (already detected but
  rejected) is the first candidate to prove the seam.
- Engine classes register only when that engine is active.
- Engine packs testable in isolation against core.
- Single engine-id registry shared with recipes, APK auto-detection, and wrapper
  profiles; unknown engine becomes a clean "no descriptor" error instead of a
  silent fallback to the Unity path.

### Cautions

- No over-abstraction: core/stubs/engine pack only, static linkage, const table.
- Minimize public-header churn: keep `runtime_mode` / an int engine id as the only
  public knob so wrapper ABI barely moves.
- Do not move generic Android framework behavior into engine packs.

### Migration sketch

1. Introduce `talos_engine_desc_t` + table wrapping the three existing engines with
   no behavior change; replace dispatch and defaults; keep enum values as ids.
2. Move engine class registration into per-engine `register_classes(env)`.
3. Move framework-internal mode branches into descriptor data/ops.
4. Implement SDL as the first engine built through the new seam.

---

## 3. Version-Tolerant Game Identification & Optimal Config

### Goal

Given *any* APK for a game — different versions, mirrors, repacks/re-signed mods —
identify the game and run it with the best available config, rather than keying on
exact `(package, versionCode)` (too brittle: APK ecosystem varies, every update
would orphan a recipe).

### Identity vs. version

- **Identity signals (stable):** package name, signing certificate fingerprint,
  engine type + engine version string, ABI, native library name set, DEX top-level
  package roots, activity class, app label, a few asset strings.
- **Version signals (volatile):** versionCode/versionName, library hashes, code
  bytes, obfuscated member names.
- Recipes should hold version-stable knowledge (engine mode, activity, SDK stubs,
  `[jni.deny]`/`[jni.hooks]` keyed by class/member/signature, display/gamepad
  defaults). Version-sensitive things (binary patches, symbol-dependent hooks) are
  guarded at runtime, never matched by version number.

### Matching tiers

1. **Exact** — package + versionCode + cert fingerprint (recipe tuned for that build).
2. **Package family** — package (+ original cert). Common case: another version from
   a mirror. Apply recipe, label "version untested".
3. **Content fingerprint** — package renamed (repacks, "mod" APKs, regional
   publishers). Score on cheap stable signals (engine/version, ABI, lib name set,
   DEX roots, activity, label, asset strings) against known fingerprints.
   Must stay cheap on slow console hardware — no full APK/OBB hashing.
4. **Unknown** — generic drop-in path: engine descriptor defaults +
   `--generate-config` tracing; offer to save/share the traced config as a new recipe.

UI reports confidence and match reason, e.g. "Recognized as Game X — matched by
package; version 1.3.1 not in catalog (recipe verified on 1.2.x)".

### Graceful degradation (what makes version-independence safe)

- **Feature-detect hooks:** missing class/member → log and skip that hook rather
  than abort; probe tracing surfaces anything new the version expects.
- **Guard binary patches with bytes, not offsets or versions:** verify hash/signature
  of target bytes (or resolve via exported symbol); skip patch + warn on mismatch.
- **Layered config composition:** engine defaults → game recipe → optional
  exact-version override → user overrides. "Optimal config" is a merge precedence,
  and user settings always survive.

### Data additions

- Extend `apk_inspect` with signing-cert fingerprint (`META-INF`/v2 signing block)
  and a cheap content fingerprint (it already extracts package, activity, engine,
  versionCode).
- Recipe manifest: `match` (package patterns, cert fingerprints, fingerprint hashes,
  optional versionCode ranges), `requires` (engine, ABI, expected libs/symbols),
  INI fragment, optional version-scoped overrides and guarded patches.
- Note: mods/repacks are re-signed, so cert matching identifies genuine builds only;
  the content-fingerprint tier covers the rest.

---

## 4. Config-Driven Touch & Handheld Controls

**Status:** implemented (all 8 tasks shipped; see
`.claude/PRPs/plans/config-driven-control-supports.plan.md` for the original
design and `docs/porting-guide.md` for the user-facing `[input.*]` reference).

### Goal

Make Android games with touch-only UIs, partial gamepad support, or tilt mechanics
playable on handheld Linux devices (RG351P/ArkOS) via gamepad → touch/sensor
synthesis, configured declaratively — no touchscreen, no game binary changes.

### Implementation

- **8-finger multi-touch:** `m2_input_event_t` carries 8 pointers
  (`M2_INPUT_MAX_POINTERS`); `ACTION_POINTER_DOWN` / `ACTION_POINTER_UP` packing
  flows through M5 touch slots (`src/input/sdl2_input_m5.c`), `AMotionEvent`
  getters (`src/stubs/ndk_stubs_m1.c`) and Java `MotionEvent`
  (`src/jni/android_framework_m2.cpp`).
- **Unity `on_filter_input` parity:** the Unity input loop
  (`src/engines/unity/android_unity_m2.cpp`) calls `cfg->on_filter_input` and
  skips filtered events, matching NativeActivity.
- **Declarative action layers & bindings (`m5_input`):**
  `src/input/sdl2_input_m5.c` implements the control-profile engine (button →
  key / touch tap-hold / timed swipe / layers; stick → virtual touch joystick or
  relative drag; hold/toggle layers with stuck-touch cleanup; virtual pointer
  IDs 64..79 kept disjoint from physical 0..31, 79 reserved for the cursor).
- **Virtual mouse cursor overlay:** toggleable hotkey-driven GLES2 cursor quad
  rendered in `m3_eglSwapBuffers` (`src/graphics/egl_gles_m3.c`,
  `m3_graphics_set_cursor(...)`), with throttled `[M5-CURSOR] x=... y=...` logs
  for layout authoring. Respects the CMake DAG (`talos_loader`/`talos_graphics`
  never depend on `talos_input`).
- **Synthetic sensors:** Accelerometer / Gyroscope / Gravity from stick tilt via
  `m5_input_get_sensor_sample`, delivered both through the 104-byte ARM NDK
  `ASensorEvent` queue + provider (`src/stubs/ndk_stubs_m1.c`,
  `ndk_sensor_set_provider`) and Java `SensorManager` / `SensorEventListener`
  (`src/jni/android_sensor_m2.cpp`, dispatched per frame by the Unity and
  NativeActivity loops).
- **Config & CLI:** `[input.*]` INI parser
  (`src/loader/talos_input_config.c`), `--cursor-hotkey` / `--accel-stick` flags
  (`src/loader/talos_cli.c`), and the heap control profile built in
  `src/loader/talos_runtime.c` (wrapper `profile.control_profile` defaults → CLI
  → INI, INI wins) wired into `opts->m5.control_profile`, the frame-poll cursor
  mirror, the sensor provider, and shutdown cleanup; usage text in
  `src/loader/talos_app.c`.
- **Tests:** `tests/test_m5_input.cpp`, `tests/test_m3_graphics.cpp`,
  `tests/test_ndk_runtime.cpp`, `tests/test_apk_config.cpp`,
  `tests/test_cli.cpp`, `tests/test_runtime_prepare.cpp`,
  `tests/test_m2_state.cpp`.

### Relation to the rest of the roadmap

- Control layouts (`[input.*]`) are exactly the kind of version-stable, per-game
  data that belongs in a **recipe** (section 1/3) — the hub can ship layouts with
  each game's INI, and the `[M5-CURSOR]` coordinate logging is the authoring tool.
- Lives in shared M5 input core, independent of the engine-pack split (section 2).

---

## Open Questions

- Where the recipe index is hosted (git repo vs. static JSON index) and whether the
  index is signed.
- Whether the hub client ships as a `talos-loader` flag or a separate `talos-hub`
  binary (and how it relates to the console UI).
- Exact content-fingerprint signal set and scoring thresholds.
- Whether prebuilt wrappers are ever offered, or source-build only.
- `TALOS_ABI_VERSION` constant: where it lives and what it covers.
