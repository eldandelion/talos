# Plan: Config-Driven Handheld Control Supports (Touch, Cursor, Sensors & Input Layers)

## Summary
Add full config-driven handheld control translation to Talos (`m5_input`, `m3_graphics`, `ndk_stubs_m1`, `talos_runtime`, and `talos_app`) so Android games with partial gamepad support, touch-only UIs, or accelerometer/gyroscope tilt mechanics are playable on handheld Linux devices (RG351P/ArkOS) without touching game binaries. This includes 8-finger multi-touch pointer encoding, a declarative action-layer and binding engine (button→key/touch/swipe, stick→virtual touch joystick/relative drag), a toggleable GLES2 virtual mouse cursor overlay with coordinate logging, and synthetic Accelerometer/Gyroscope/Gravity sensors exposed via both the 104-byte ARM NDK `ASensor*` ABI and Java `android/hardware/SensorManager`. All cross-module integration honors the strict `CMakeLists.txt` dependency DAG (`talos_loader` and `talos_graphics` never depend on `talos_input`).

## User Story
As a handheld Linux user playing Android games on RG351P/ArkOS,
I want gamepad buttons and analog sticks to drive touch buttons, virtual joysticks, a toggleable virtual mouse cursor, and simulated phone tilt sensors via config,
So that partial-gamepad, touch-only, and tilt-controlled Android games are playable without a touchscreen or recompiled code.

## Problem → Solution
Currently, `m2_input_event_t` supports at most 2 touch pointers, `jni_bridge_m2.cpp` skips `cfg->on_filter_input` (unlike `native_activity_m2.cpp`), `sdl2_input_m5.c` hardcodes 1:1 gamepad-to-Android key/axis forwarding with no touch/swipe/layer/cursor synthesis, `ndk_stubs_m1.c` stubs out `ASensorManager`/`ASensorEventQueue` returning `NULL`/`-1`, and `android_classes_m2.cpp` lacks `"sensor"` in `JavaContext::getSystemService` and `android.hardware.sensor.*` in `JavaPackageManager::hasSystemFeature`. → Expand `m2_input_event_t` to 8 pointers with proper `ACTION_POINTER_DOWN`/`UP` tracking, fix Unity `on_filter_input` parity, implement a deterministic `m5_control_profile_t` mapping engine with `m5_input_tick(dt_ms)`, render a state-safe GLES2 cursor quad in `m3_eglSwapBuffers` via `m3_graphics_set_cursor(...)`, implement real 104-byte ARM `ASensorEvent` queues via `ndk_sensor_set_provider(...)` plus Java `SensorManager`/`SensorEventListener` per-frame dispatch, and wire all providers and `[input.*]` config/CLI flags in `talos_app.c`.

## Metadata
- **Complexity**: Large
- **Source PRD**: N/A (standalone architecture specification)
- **PRD Phase**: N/A
- **Estimated Files**: 16 files updated (with optional `[input.*]` parser hook for `talos_config` when Plan 1 is present)

---

## UX Design

### Before
```
┌──────────────────────────────────────────────────────────┐
│ Handheld Gamepad (RG351P / ArkOS)                        │
│  - Sticks/Buttons -> 1:1 Android KeyEvent / Joystick     │
│  - Touch-only menus: UNREACHABLE (no touchscreen)        │
│  - Virtual joysticks / swipe gestures: IMPOSSIBLE        │
│  - Tilt/racing games: NO SENSOR DATA (ASensor stubs -1)  │
│  - Multi-touch >2 fingers: TRUNCATED                     │
│  - Unity path: on_filter_input NOT CALLED                │
└──────────────────────────────────────────────────────────┘
```

### After
```
┌──────────────────────────────────────────────────────────┐
│ Handheld Gamepad + Config-Driven M5 Control Engine       │
│  - Hotkey (e.g. L3 / Select+X) -> Toggle Virtual Cursor  │
│    • Crisp GLES2 cursor quad drawn over frame            │
│    • Stick moves cursor; A = tap/drag; B = Android BACK  │
│    • Logs "[M5-CURSOR] x=0.812 y=0.435" for config authoring │
│  - Action Layers (Hold / Toggle with stuck-touch cleanup)│
│    • Button -> Key remap | Touch Tap/Hold | Timed Swipe  │
│    • Stick  -> Virtual Touch Joystick | Relative Drag    │
│    • Stick  -> Synthetic Accel / Gyro / Gravity tilt     │
│  - Physical + Virtual Pointers (up to 8 fingers, IDs     │
│    0..31 physical, 64..79 virtual, zero ID collision)    │
└──────────────────────────────────────────────────────────┘
```

### Interaction Changes
| Touchpoint | Before | After | Notes |
|---|---|---|---|
| Touch-only menus / dialogs | Inaccessible on non-touch handhelds | Toggle virtual cursor via configured hotkey; move with stick, `A` taps/drags, `B` sends `KEYCODE_BACK` | Also logs normalized `[M5-CURSOR] x=... y=...` when enabled/clicked |
| Touch buttons & swipes | Fixed 1:1 gamepad buttons only | Buttons map to keycodes, screen tap/hold coordinates, timed swipes, or layer hold/toggle | Releasing or switching layers sends `ACTION_UP`/`ACTION_POINTER_UP` for active virtual touches |
| Virtual on-screen sticks | No stick-to-touch synthesis | Stick maps to bounded touch joystick (`center`, `radius`, `recenter`) or continuous relative drag | Multiple sticks + buttons can hold up to 8 simultaneous pointers |
| Tilt-controlled games | `ASensorManager` returns `NULL`; Java `"sensor"` returns `nullptr` | Synthetic `ACCELEROMETER`, `GYROSCOPE`, `GRAVITY` fed from stick tilt | Dispatched via NDK `ASensorEventQueue` (104-byte ARM ABI) and Java `SensorEventListener.onSensorChanged` |
| Unity `on_filter_input` | Skipped in `jni_bridge_m2.cpp` | Invoked before `m2_create_input_event_obj` | Matches `native_activity_m2.cpp` behavior |

---

## Mandatory Reading

Files that MUST be read before implementing:

| Priority | File | Lines | Why |
|---|---|---|---|
| P0 (critical) | `CMakeLists.txt` | 59-160 | Enforces the module DAG (`talos_loader` ← `talos_runtime`/`talos_graphics`/`talos_input` ← `talos_app`) |
| P0 (critical) | `include/loader/m2_runtime.h` | 12-111 | `m2_input_event_t` (expand to 8 pointers) and `m2_config_t` callbacks |
| P0 (critical) | `src/input/sdl2_input_m5.c` | 11-135, 257-380, 585-786 | Ring buffer, joystick coalescing, `push_touch_locked`, SDL event polling, programmatic push APIs |
| P0 (critical) | `src/graphics/egl_gles_m3.c` | 17-355, 421-476, 1372-1399, 1936-1985 | No-`<GLES2/gl2.h>` rule, `host_gles_symbol`, `m3_eglSwapBuffers` before `capture_frame_from_bound_ctx`, `m3_graphics_shutdown` |
| P0 (critical) | `src/stubs/ndk_stubs_m1.c` | 490-539, 871-990 | `AMotionEvent` pointer bounds (`< 2u`), `ASensor*` stubs and `k_ndk_m1` symbol table |
| P1 (important) | `src/jni/android_classes_m2.cpp` | 852-867, 1088-1150, 1215-1225, 2059-2196, 2532-2554 | `hasSystemFeature`, `JavaMotionEvent`, `getSystemService`, JNI hooks, `m2_create_input_event_obj` |
| P1 (important) | `src/jni/jni_bridge_m2.cpp` | 412-479 | Unity frame loop: `on_frame_poll`, `pop_input_event` (missing `on_filter_input`), `nativeRender` |
| P1 (important) | `src/jni/native_activity_m2.cpp` | 180-226 | NativeActivity frame loop: `on_filter_input` pattern and `ndk_input_queue_push` |
| P1 (important) | `src/loader/talos_app.c` | 109-196, 241-696 | CLI arg parsing, `m2_config_t`/`m3_cfg`/`m5_cfg` wiring, `cleanup_all` order |
| P2 (reference) | `tests/test_m5_input.cpp` | 1-80 | `TEST_CHECK`, `read_softfp_float_a`, controller DB setup |
| P2 (reference) | `tests/test_m3_graphics.cpp` | 19-80, 194-371 | `f2u`, `ABI_SOFTFP` test pattern, Mesa Surfaceless + `m3_graphics_read_last_frame_rgba` |
| P2 (reference) | `tests/test_ndk_runtime.cpp` | 225-326 | `talos_lookup_dynlib`, `u2f`, `ALooper` + `AInputQueue` tests |

## External Documentation

| Topic | Source | Key Takeaway |
|---|---|---|
| Android NDK `ASensorEvent` 32-bit ARM ABI | NDK `<android/sensor.h>` (`armeabi-v7a`) | `sizeof(ASensorEvent) == 104` (`0x68`): `int32_t version` (`+0x00`, `104`), `int32_t sensor` (`+0x04`), `int32_t type` (`+0x08`: accel=`1`, gyro=`4`, gravity=`9`), `int32_t reserved0` (`+0x0c`), `int64_t timestamp` (`+0x10`, ns), `float data[16]` / `ASensorVector` (`+0x18`: `x,y,z` + `int8_t status` + `uint8_t reserved[3]`), `uint32_t flags` (`+0x58`), `int32_t reserved1[3]` (`+0x5c`). Verify with `_Static_assert`. |
| Android `MotionEvent` multi-touch action packing | Android `MotionEvent` SDK | Single finger: `ACTION_DOWN=0`, `ACTION_UP=1`, `ACTION_MOVE=2`, `ACTION_CANCEL=3`. Additional fingers: `ACTION_POINTER_DOWN=5`, `ACTION_POINTER_UP=6`, packed as `(pointer_index << 8) | action` (`ACTION_POINTER_INDEX_MASK = 0xFF00`, `ACTION_POINTER_INDEX_SHIFT = 8`). `getActionMasked()` = `action & 0xFF`, `getActionIndex()` = `(action >> 8) & 0xFF`. |
| GLES2/3 vertex attrib state preservation | OpenGL ES 2.0 / 3.0 Spec (`glGetVertexAttribiv` / `glGetVertexAttribPointerv`) | Before drawing an overlay quad in `m3_eglSwapBuffers`, `GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING` (`0x889F`) for attrib `0` must be saved and rebound to `GL_ARRAY_BUFFER` (`0x8892`) **before** calling `glVertexAttribPointer(0, ...)` to restore guest attrib `0` pointer/VBO state (especially when guest drew from client memory with VBO `0` vs a VBO). Also save/bind `0` for `GL_VERTEX_ARRAY_BINDING` (`0x85B5`) on ES3. |

---

## Patterns to Mirror

### NAMING_CONVENTION
```c
// SOURCE: include/loader/m5_input.h:57-71
typedef enum {
    M5_RSTICK_Z_RZ  = 0, /* Standard Android InputDevice right stick: AXIS_Z (11) / AXIS_RZ (14) */
    M5_RSTICK_RX_RY = 1  /* Unity 5.x / Xbox-mapped right stick: AXIS_RX (12) / AXIS_RY (13) */
} m5_right_stick_mode_t;

typedef struct {
    int                   width;              /* Display width for pointer/touch scaling (default 480) */
    int                   height;             /* Display height for pointer/touch scaling (default 320) */
    float                 stick_deadzone;     /* Normalized deadzone in [0, 0.5] (default 0.08) */
    ...
} m5_input_config_t;
```

### ERROR_HANDLING
```c
// SOURCE: src/loader/talos_app.c:391-400
        } else if (strcmp(argv[i], "--deadzone") == 0 && i + 1 < argc) {
            const char *dz_str = argv[++i];
            char *endp = NULL;
            float dz = strtof(dz_str, &endp);
            if (endp == dz_str || *endp != '\0' || dz < 0.0f || dz > 0.5f) {
                fprintf(stderr, "Invalid --deadzone value '%s' (expected float in [0.0, 0.5])\n", dz_str);
                return 1;
            }
            m5_cfg.stick_deadzone = dz;
```
- Invalid arguments/config print a contextual error to `stderr` and return `1` or `-1` cleanly without crashing.
- Null pointers and out-of-range bounds return `0` / `-1` / `NULL` gracefully.

### LOGGING_PATTERN
```c
// SOURCE: src/loader/talos_app.c:571-573, 662-668
        printf("[M5] Input ready: controllers=%d virtual_gamepad=%d preset=\"%s\"\n",
               m5_input_get_controller_count(), m5_cfg.virtual_gamepad,
               m5_input_get_gamepad_name(1));
```
- Module-tagged prefixes: `[M1]`, `[M2]`, `[M3]`, `[M4]`, `[M5]`, `[M5-CURSOR]`, `[NativeActivity]`.

### REPOSITORY_PATTERN
```c
// SOURCE: CMakeLists.txt:59-160 (module dependency DAG)
target_link_libraries(talos_loader PUBLIC jnivm pthread dl m z)
target_link_libraries(talos_runtime PUBLIC talos_loader)
target_link_libraries(talos_graphics PUBLIC talos_loader ${SDL2_LIBRARIES})
target_link_libraries(talos_audio PUBLIC talos_loader ${SDL2_LIBRARIES})
target_link_libraries(talos_input PUBLIC talos_loader ${SDL2_LIBRARIES})
target_link_libraries(talos_app PUBLIC talos_input talos_audio talos_graphics talos_runtime)
```
```c
// SOURCE: include/loader/m2_runtime.h:103-111 (decoupled callback injection)
    void      (*on_frame_poll)(int *out_quit_requested);
    int       (*pop_input_event)(m2_input_event_t *out_ev);
    int       (*pop_focus_event)(int *out_has_focus);
    int       (*is_gamepad_present)(void);
    const char *(*get_gamepad_name)(int device_id);
    void      (*on_input_injected)(void);
    uint32_t  (*get_swap_count)(void);
    uint32_t  (*get_draw_count)(void);
} m2_config_t;
```
- **Invariant**: Neither `talos_loader` nor `talos_graphics` may link or include `talos_input`. `talos_app.c` bridges them via callbacks/push APIs (`m3_graphics_set_cursor`, `ndk_sensor_set_provider`, `cfg.poll_sensor_sample`).

### SERVICE_PATTERN
```c
// SOURCE: src/input/sdl2_input_m5.c:49-67, 92-117
static void enqueue_locked(const m2_input_event_t *ev) {
    if (g_q_count >= M5_EVENT_QUEUE_CAP) {
        /* Drop oldest event to keep most recent input responsive */
        g_q_head = (g_q_head + 1u) % M5_EVENT_QUEUE_CAP;
        g_q_count--;
    }
    g_queue[g_q_tail] = *ev;
    g_q_tail = (g_q_tail + 1u) % M5_EVENT_QUEUE_CAP;
    g_q_count++;
...
```
```c
// SOURCE: src/graphics/egl_gles_m3.c:1388-1396
    uint32_t idx = __atomic_add_fetch(&g_swap_count, 1u, __ATOMIC_RELAXED);
    if (!is_pb && tls_cur_ctx != M3_EGL_NO_CONTEXT) {
        capture_frame_from_bound_ctx(sw, sh, idx);
        if (g_active_backend == M3_BACKEND_SDL2 && g_sdl_win) {
            SDL_GL_SwapWindow(g_sdl_win);
        } else if (p_glFinish) {
            p_glFinish();
        }
    }
```

### TEST_STRUCTURE
```cpp
// SOURCE: tests/test_m5_input.cpp:21-27, 46-55
#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

static jfloat read_softfp_float_a(JNIEnv *jenv, jobject obj, jmethodID mid, jvalue *args) {
    typedef uint32_t (ABI_SOFTFP *call_float_a_t)(JNIEnv *, jobject, jmethodID, jvalue *);
    call_float_a_t fn = nullptr;
    void *raw = (void *)jenv->functions->CallFloatMethodA;
    std::memcpy(&fn, &raw, sizeof(fn));
    uint32_t bits = fn(jenv, obj, mid, args);
    jfloat val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}
```
```cpp
// SOURCE: tests/test_m3_graphics.cpp:208-215
    /* g++ 8 silently drops pcs("aapcs") on function-pointer typedefs, so a hardfp caller
     * would pass floats in s0-s3. Emulate a softfp guest caller by passing the raw
     * IEEE-754 bit patterns as uint32_t in core registers / stack (identical layout). */
    typedef void (*pfn_glVertexAttrib4f)(GLuint, uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (*pfn_glUniform4f)(GLint, uint32_t, uint32_t, uint32_t, uint32_t);
```

---

## Files to Change

| File | Action | Justification |
|---|---|---|
| `include/loader/m2_runtime.h` | UPDATE | Define `M2_INPUT_MAX_POINTERS 8`, expand `pointer_ids`/`x`/`y` arrays, add `poll_sensor_sample` callback in `m2_config_t` |
| `include/loader/m5_input.h` | UPDATE | Add `M5_ACTION_POINTER_DOWN`/`UP`/`CANCEL` + packing macros, `m5_control_profile_t` structs (layers, bindings, sticks, cursor, sensors), `m5_input_tick`, cursor/sensor APIs |
| `src/input/sdl2_input_m5.c` | UPDATE | Multi-touch active pointer table (physical `0..31`, virtual `64..79`), action-layer state machine + stuck-input cleanup, tap/hold/swipe/vstick/drag/cursor/sensor synthesis, `m5_input_tick` |
| `include/loader/m3_graphics.h` | UPDATE | Declare `m3_graphics_set_cursor(int visible, float norm_x, float norm_y, int pressed)` |
| `src/graphics/egl_gles_m3.c` | UPDATE | Implement `m3_graphics_set_cursor`, draw GLES2 cursor quad in `m3_eglSwapBuffers` before `capture_frame_from_bound_ctx` with full GLES2/3 state save/restore, destroy GL resources in `m3_graphics_shutdown` |
| `include/loader/ndk_runtime.h` | UPDATE | Declare `ndk_sensor_provider_fn` and `ndk_sensor_set_provider(...)` |
| `src/stubs/ndk_stubs_m1.c` | UPDATE | Expand `AMotionEvent` pointer bounds to `M2_INPUT_MAX_POINTERS`, implement 104-byte ARM `ASensorEvent` NDK queue (`_Static_assert`-checked), add missing `ASensor*` symbols |
| `src/jni/android_classes_m2.hpp` | UPDATE | Add `poll_sensor_sample` pointer on `M2RuntimeState` and `m2_dispatch_sensor_samples(jnivm::ENV *)` |
| `src/jni/android_classes_m2.cpp` | UPDATE | Expand `JavaMotionEvent` to `M2_INPUT_MAX_POINTERS` + `getActionMasked`/`getActionIndex`, add `JavaSensor`/`JavaSensorEvent`/`JavaSensorManager` + `"sensor"` service + `hasSystemFeature` + `m2_dispatch_sensor_samples` |
| `src/jni/jni_bridge_m2.cpp` | UPDATE | Fix `on_filter_input(&ev, cfg->hook_user_data)` parity before `m2_create_input_event_obj`; call `m2_dispatch_sensor_samples(env.get())` per frame |
| `src/jni/native_activity_m2.cpp` | UPDATE | Call `m2_dispatch_sensor_samples` per frame alongside `ndk_input_queue_push` |
| `include/loader/talos_app.h` | UPDATE | Add `const m5_control_profile_t *control_profile` on `talos_game_profile_t` |
| `src/loader/talos_app.c` | UPDATE | Wire `m5_cfg.control_profile`, `ndk_sensor_set_provider`, `cfg.poll_sensor_sample`, `on_frame_poll` wrapper (calls `m5_input_poll_sdl_events`, `m5_input_tick`, `m3_graphics_set_cursor`), CLI flags (`--cursor-hotkey`, `--accel-stick`), and `[input.*]` `talos_config` integration if present |
| `tests/test_m5_input.cpp` | UPDATE | Unit tests for 4-finger multi-touch, button→touch/hold/swipe, stick→vstick/drag, layer hold/toggle cleanup, cursor toggle/move/click, and synthetic sensor values |
| `tests/test_m3_graphics.cpp` | UPDATE | Test `m3_graphics_set_cursor` pixel output via `m3_graphics_read_last_frame_rgba` on Mesa Surfaceless and verify GL state + `g_draw_count` preservation |
| `tests/test_ndk_runtime.cpp` | UPDATE | Test 104-byte `ASensorEvent` NDK queue (`ASensorManager_*` / `ASensorEventQueue_*`), `AMotionEvent` 4-pointer getters, and Java `SensorManager` + `SensorEventListener.onSensorChanged` |

## NOT Building
- **No on-screen button-editor GUI or virtual gamepad skin overlay**: Only the lightweight virtual mouse cursor quad is rendered; button coordinate discovery uses normalized `[M5-CURSOR] x=... y=...` console logs.
- **No non-motion sensors**: Do not implement magnetometer, GPS/location, camera, proximity, light, or step-counter sensors (`ACCELEROMETER`, `GYROSCOPE`, and `GRAVITY` derived from stick tilt cover racing and motion games).
- **No direct dependency from `talos_loader` or `talos_graphics` onto `talos_input`**: Keep `CMakeLists.txt` library links unchanged; all cross-module bridges use function pointers (`ndk_sensor_set_provider`, `cfg.poll_sensor_sample`) or state setters (`m3_graphics_set_cursor`) called from `talos_app.c` / tests.

---

## Step-by-Step Tasks

### Task 1: Expand `m2_input_event_t` & Fix Unity `on_filter_input` Parity
- **ACTION**: Update `include/loader/m2_runtime.h` and `src/jni/jni_bridge_m2.cpp`.
- **IMPLEMENT**:
  1. In `include/loader/m2_runtime.h`, add `#define M2_INPUT_MAX_POINTERS 8` right below `M2_INPUT_MAX_AXES`.
  2. Change `pointer_ids[2]`, `x[2]`, `y[2]` in `m2_input_event_t` to `pointer_ids[M2_INPUT_MAX_POINTERS]`, `x[M2_INPUT_MAX_POINTERS]`, `y[M2_INPUT_MAX_POINTERS]`.
  3. Add sensor polling callback to `m2_config_t` (for Java `SensorManager` without coupling `talos_runtime` to `talos_input`):
     ```c
     int (*poll_sensor_sample)(int sensor_type, float *out_xyz, int64_t *out_timestamp_ns);
     ```
     (Returns `1` if active sample available, `0` otherwise; `sensor_type` uses Android `TYPE_ACCELEROMETER=1`, `TYPE_GYROSCOPE=4`, `TYPE_GRAVITY=9`.)
  4. In `src/jni/jni_bridge_m2.cpp` inside the `pop_input_event` loop (`lines 440-457`), invoke `cfg->on_filter_input(&ev, cfg->hook_user_data)` before `m2_create_input_event_obj`, and skip injection if `ev.type == M2_INPUT_NONE`, matching `native_activity_m2.cpp:199-207`:
     ```cpp
     if (cfg->on_filter_input) {
         cfg->on_filter_input(&ev, cfg->hook_user_data);
     }
     if (ev.type == M2_INPUT_NONE) {
         continue;
     }
     ```
- **MIRROR**: `src/jni/native_activity_m2.cpp:198-207` for `on_filter_input` + `M2_INPUT_NONE` check.
- **IMPORTS**: Existing headers only (`<stddef.h>`, `<stdint.h>`).
- **GOTCHA**: `jni_bridge_m2.cpp` must check `ev.type == M2_INPUT_NONE` **before** calling `jenv->PushLocalFrame(16)` (or pop cleanly on skip) so local frame push/pop stays balanced.
- **VALIDATE**: `cmake --build build -j4 && ctest --test-dir build --output-on-failure` (existing tests still pass).

### Task 2: 8-Finger Multi-Touch Pointer Tracking (`m5_input`, `ndk_stubs_m1`, `JavaMotionEvent`)
- **ACTION**: Update `include/loader/m5_input.h`, `src/input/sdl2_input_m5.c`, `src/stubs/ndk_stubs_m1.c`, and `src/jni/android_classes_m2.cpp`.
- **IMPLEMENT**:
  1. In `include/loader/m5_input.h`:
     - Add Android `MotionEvent` multi-touch action constants and packing helper macros:
       ```c
       #define M5_ACTION_CANCEL            3
       #define M5_ACTION_POINTER_DOWN      5
       #define M5_ACTION_POINTER_UP        6
       #define M5_ACTION_MASK              0xFF
       #define M5_ACTION_POINTER_INDEX_SHIFT 8
       #define M5_PACK_POINTER_ACTION(act, idx) (((act) & M5_ACTION_MASK) | (((idx) & 0xFF) << M5_ACTION_POINTER_INDEX_SHIFT))
       ```
     - Define non-colliding pointer ID bands:
       ```c
       #define M5_PHYS_POINTER_ID_BASE     0   /* 0..31 for SDL mouse/finger IDs */
       #define M5_VIRT_POINTER_ID_BASE     64  /* 64..79 for mapped virtual touches/cursor */
       ```
  2. In `src/input/sdl2_input_m5.c`:
     - Replace single-pointer `push_touch_locked` with an active touch pointer table (`static struct { int active; int32_t id; float x; float y; } g_touch_pts[M2_INPUT_MAX_POINTERS];`).
     - Map SDL mouse pointer ID (`0`) and SDL finger IDs to physical IDs (`id & 0x1F` avoiding collisions within `0..31`), while virtual bindings allocate IDs `64..79`.
     - Implement `emit_touch_locked(int32_t req_action, int32_t pointer_id, float x, float y)`:
       - `M5_ACTION_DOWN`: if `pointer_id` already active, update coords and emit `M5_ACTION_MOVE`; else if active count `< M2_INPUT_MAX_POINTERS`, append at `idx`:
         - If active count was `0`, emit `M5_ACTION_DOWN` (`pointer_count = 1`).
         - If active count was `>= 1`, emit `M5_PACK_POINTER_ACTION(M5_ACTION_POINTER_DOWN, idx)` with all active pointers in `pointer_ids[]`/`x[]`/`y[]`.
       - `M5_ACTION_MOVE`: update slot coords (if active) and emit `M5_ACTION_MOVE` with all active pointers.
       - `M5_ACTION_UP` / `M5_ACTION_CANCEL`: find `idx`; if active count `== 1`, emit `M5_ACTION_UP` (or `M5_ACTION_CANCEL`) with `pointer_count = 1`, then clear slot; if active count `> 1`, emit `M5_PACK_POINTER_ACTION(M5_ACTION_POINTER_UP, idx)` with all current pointers **still present** in the arrays (Android contract requires the lifted pointer to remain in the event at `actionIndex`), then compact `g_touch_pts`.
     - Keep `push_touch_locked` / `m5_input_push_touch` calling `emit_touch_locked` (for `SDL_FINGER*` normalize/clamp `pointer_id` into `0..31` via a small SDL `SDL_FingerID`→slot hash/table so 64-bit SDL finger IDs never collide with `64..79`).
  3. In `src/stubs/ndk_stubs_m1.c:504-519`:
     - Replace `< 2u` / `>= 2u` checks in `ndk_AMotionEvent_getPointerId`, `ndk_AMotionEvent_getX`, `ndk_AMotionEvent_getY` with `M2_INPUT_MAX_POINTERS` and clamp `ev->pointer_count` in `ndk_AMotionEvent_getPointerCount` (`[1, M2_INPUT_MAX_POINTERS]`).
  4. In `src/jni/android_classes_m2.cpp:1088-1150, 2105-2122, 2532-2553`:
     - Expand `JavaMotionEvent::pointer_ids`, `x`, `y` to `[M2_INPUT_MAX_POINTERS]`.
     - Replace `< 2` with `< M2_INPUT_MAX_POINTERS` in `getPointerId`, `getX`, `getY`, `getAxisValue2`, `obtainFrom`, and `m2_create_input_event_obj`.
     - Add `getActionMasked() const { return action & 0xFF; }` and `getActionIndex() const { return (action >> 8) & 0xFF; }` and hook them on `android/view/MotionEvent` in `hook_android_framework`.
- **MIRROR**: `src/input/sdl2_input_m5.c:119-135` (`push_touch_locked`), `src/jni/android_classes_m2.cpp:1088-1150` (`JavaMotionEvent`).
- **IMPORTS**: `"loader/m2_runtime.h"`, `"loader/m5_input.h"`.
- **GOTCHA**: On `ACTION_POINTER_UP`, Android expects `getPointerCount()` to still include the lifting finger and `getActionIndex()` to point to it; compact the active table **after** calling `enqueue_locked`. Also clamp `ev.axes[M5_AXIS_X]` / `ev.axes[M5_AXIS_Y]` to `x[0], y[0]`.
- **VALIDATE**: Build and verify existing `talos_input_tests` and `talos_ndk_tests` pass.

### Task 3: Declarative Action-Layer, Touch/Swipe/Stick Mapping, Virtual Cursor & Synthetic Sensors in `m5_input`
- **ACTION**: Extend `include/loader/m5_input.h` and `src/input/sdl2_input_m5.c`.
- **IMPLEMENT**:
  1. In `include/loader/m5_input.h`, define pure-C declarative control profile types (independent of `talos_config` so `talos_input` has zero config-parser dependency):
     - Constants: `M5_MAX_LAYERS 8`, `M5_MAX_BUTTON_BINDINGS 32`, `M5_MAX_STICK_BINDINGS 8`.
     - `m5_button_id_t`: canonical logical gamepad buttons (`M5_BTN_A`, `B`, `X`, `Y`, `L1`, `R1`, `L2`, `R2`, `L3`, `R3`, `START`, `SELECT`, `GUIDE`, `DPAD_UP`, `DPAD_DOWN`, `DPAD_LEFT`, `DPAD_RIGHT`, `M5_BTN_COUNT`).
     - `m5_stick_id_t`: `M5_STICK_LEFT`, `M5_STICK_RIGHT`, `M5_STICK_DPAD`.
     - `m5_bind_action_t`:
       - `M5_BIND_NONE = 0`
       - `M5_BIND_PASSTHROUGH` (default key/joystick behavior)
       - `M5_BIND_KEY` (`keycode`)
       - `M5_BIND_TOUCH_TAP` (`norm_x`, `norm_y` — down on press, up on release; alias `M5_BIND_TOUCH_HOLD`)
       - `M5_BIND_SWIPE` (`norm_x`, `norm_y` -> `norm_x2`, `norm_y2`, `duration_ms`)
       - `M5_BIND_LAYER_HOLD` (`target_layer` 1..7)
       - `M5_BIND_LAYER_TOGGLE` (`target_layer` 1..7)
       - `M5_BIND_CURSOR_TOGGLE` (toggles virtual cursor overlay)
       - `M5_BIND_PASSTHROUGH_BLOCK` (suppresses default key/axis output)
     - `m5_stick_mode_t`:
       - `M5_STICK_PASSTHROUGH = 0`
       - `M5_STICK_TOUCH_JOYSTICK` (`center_x`, `center_y`, `radius_x`, `radius_y`, `recenter_on_release`)
       - `M5_STICK_TOUCH_DRAG` (`anchor_x`, `anchor_y`, `sensitivity`, `recenter_on_release`)
       - `M5_STICK_SENSOR_ACCEL` (`max_tilt_g`, `invert_x`, `invert_y`)
       - `M5_STICK_SENSOR_GYRO` (`max_rad_s`, `invert_x`, `invert_y`)
     - `m5_layer_profile_t`: `char name[32]; int suppress_unmapped; m5_button_binding_t buttons[M5_MAX_BUTTON_BINDINGS]; size_t button_count; m5_stick_binding_t sticks[M5_MAX_STICK_BINDINGS]; size_t stick_count;`
     - `m5_cursor_config_t`: `int enabled; int start_active; m5_button_id_t toggle_btn; m5_button_id_t toggle_chord_btn;` (e.g., `SELECT + X` or single `L3`)`; float speed_px_per_sec; int log_coords;`
     - `m5_sensor_config_t`: `int accel_enabled; int gyro_enabled; float smoothing;`
     - `m5_control_profile_t`: `m5_layer_profile_t layers[M5_MAX_LAYERS]; size_t layer_count; m5_cursor_config_t cursor; m5_sensor_config_t sensor;`
     - Add `const m5_control_profile_t *control_profile;` to `m5_input_config_t`.
     - Export runtime APIs:
       ```c
       void m5_input_set_control_profile(const m5_control_profile_t *profile);
       void m5_input_tick(uint32_t dt_ms);
       void m5_input_get_cursor_state(int *out_visible, float *out_norm_x, float *out_norm_y, int *out_pressed);
       int  m5_input_get_sensor_sample(int sensor_type, float *out_xyz, int64_t *out_timestamp_ns);
       void m5_input_push_sensor(int sensor_type, float x, float y, float z, int64_t timestamp_ns);
       void m5_input_push_button(m5_button_id_t btn, int pressed); /* deterministic headless testing */
       ```
  2. In `src/input/sdl2_input_m5.c`:
     - Maintain layer stack/active state (`g_base_layer`, `g_held_layer`, `g_toggled_layer`), per-button active virtual pointer IDs, active timed swipe state (`active, pointer_id, x0, y0, x1, y1, elapsed_ms, duration_ms`), virtual joystick/drag pointer slots (allocated from `64..79`), cursor state (`visible`, `norm_x`, `norm_y`, `pressed`, `cursor_ptr_id = 79`), and sensor state (`g_accel[3]`, `g_gyro[3]`, `g_gravity[3]`, `g_sensor_ts_ns`, `g_sensor_override[3]`).
     - **Layer cleanup invariant**: Whenever the effective active layer changes (on `LAYER_HOLD` press/release or `LAYER_TOGGLE`), immediately emit `M5_ACTION_UP` / `M5_ACTION_POINTER_UP` for all virtual touch pointers and `M5_ACTION_UP` for any remapped held keys belonging to the previous layer before activating bindings on the new layer.
     - **Virtual cursor mode**: When cursor is active (`g_cursor_visible`), stick (`LEFT` by default, or cursor stick) updates `norm_x/norm_y` in `m5_input_tick(dt_ms)` clamped to `[0.0f, 1.0f]` (`speed_px_per_sec * dt_ms / 1000.0f / width`), `A` presses/drags/releases virtual pointer `79` at `(norm_x * width, norm_y * height)` (and if `log_coords` is set, prints `[M5-CURSOR] x=%.3f y=%.3f` on press/toggle), and `B` emits `M5_KEYCODE_BACK`.
     - **Stick touch modes**:
       - `TOUCH_JOYSTICK`: When `|x| > 0 || |y| > 0`, if pointer not down, emit `DOWN` at `center`, then `MOVE` to `(center_x + x*radius_x, center_y + y*radius_y) * (w, h)`. When stick returns to `(0, 0)` and `recenter_on_release`, emit `UP`.
       - `TOUCH_DRAG`: While stick deflected, `m5_input_tick(dt_ms)` accumulates `x,y * sensitivity * dt_ms / 1000.0f` from `anchor`; if `recenter_on_release` and stick returns to `0`, emit `UP` and reset to `anchor` on next deflection.
     - **Sensor synthesis**:
       - On `M5_STICK_SENSOR_ACCEL`: convert `(x, y)` tilt into Android portrait/landscape accelerometer m/s² (`ax = x * max_tilt_g * 9.81f`, `ay = y * max_tilt_g * 9.81f`, `az = sqrtf(max(0.0f, 1.0f - (x*x + y*y)*0.5f)) * 9.81f`), plus `GRAVITY` (`sensor_type=9`). Default resting accelerometer is `(0, 0, 9.81f)` when `accel_enabled` is set and stick is centered.
       - On `M5_STICK_SENSOR_GYRO`: map `(x, y)` to angular velocity `(gx, gy, 0)` in rad/s (`* max_rad_s`).
       - `m5_input_push_sensor(...)` sets explicit sensor override values for deterministic tests.
     - Note: `m5_input_poll_sdl_events` should also compute frame `dt_ms` via `SDL_GetTicks()` and call `m5_input_tick(dt_ms)` automatically when running live, while `m5_input_tick(dt_ms)` remains directly callable in headless tests (`enable_sdl = 0`).
- **MIRROR**: `src/input/sdl2_input_m5.c:288-380` (`handle_controller_button`, `handle_controller_axis`) and `apply_deadzone` (`lines 69-76`).
- **IMPORTS**: `<math.h>`, `<pthread.h>`, `<string.h>`, `<time.h>`.
- **GOTCHA**: Never hold `g_in_mtx` while calling `SDL_PollEvent` or external callbacks; all state mutations inside `m5_input_tick` and `m5_input_set_control_profile` must lock/unlock `g_in_mtx` cleanly. Ensure `m5_input_init` copies `cfg->control_profile` by value into `g_control_profile` so callers don't have to keep temporary stack structs alive.
- **VALIDATE**: Build and run `talos_input_tests`.

### Task 4: Decoupled Virtual Cursor Overlay Rendering in `m3_graphics`
- **ACTION**: Update `include/loader/m3_graphics.h` and `src/graphics/egl_gles_m3.c`.
- **IMPLEMENT**:
  1. In `include/loader/m3_graphics.h`, declare:
     ```c
     void m3_graphics_set_cursor(int visible, float norm_x, float norm_y, int pressed);
     ```
  2. In `src/graphics/egl_gles_m3.c`:
     - Add atomic/mutex-protected cursor state (`g_cursor_visible`, `g_cursor_x`, `g_cursor_y`, `g_cursor_pressed`) updated by `m3_graphics_set_cursor`.
     - Add lazily-created GLES2 cursor shader program + 2-triangle/arrow-or-crosshair VBO (`g_cursor_prog`, `g_cursor_vbo`, `g_cursor_u_rect`, `g_cursor_u_color`) resolved via `host_gles_symbol()` (NOT `m3_*` wrappers — never increment `g_draw_count` or pollute audit stats!).
     - Required host GL symbols to resolve lazily for cursor draw & state save/restore:
       - `glCreateShader`, `glShaderSource`, `glCompileShader`, `glGetShaderiv`, `glDeleteShader`, `glCreateProgram`, `glAttachShader`, `glLinkProgram`, `glGetProgramiv`, `glDeleteProgram`, `glGetAttribLocation`, `glGetUniformLocation`
       - `glGenBuffers`, `glDeleteBuffers`, `glBindBuffer`, `glBufferData`
       - `glUseProgram`, `glEnableVertexAttribArray`, `glDisableVertexAttribArray`, `glVertexAttribPointer`, `glGetVertexAttribiv`, `glGetVertexAttribPointerv`
       - `glEnable`, `glDisable`, `glIsEnabled`, `glGetBooleanv`, `glBlendFuncSeparate`, `glBlendEquationSeparate`, `glScissor`, `glColorMask`, `glDepthMask`
       - `glBindVertexArray` (optional, for ES3 VAO save/restore)
     - Implement `draw_cursor_overlay(int sw, int sh)`:
       - Early return if `!__atomic_load_n(&g_cursor_visible, __ATOMIC_RELAXED)`.
       - Save **all** touched GL state:
         - `GL_FRAMEBUFFER_BINDING` (`0x8CA6`) -> bind `tls_active_fbo`
         - `GL_VERTEX_ARRAY_BINDING` (`0x85B5`) if `g_cfg.gles_major >= 3` -> bind `0`
         - `GL_CURRENT_PROGRAM` (`0x8B8D`)
         - `GL_ARRAY_BUFFER_BINDING` (`0x8894`), `GL_ELEMENT_ARRAY_BUFFER_BINDING` (`0x8895`)
         - Attrib `0`: `GL_VERTEX_ATTRIB_ARRAY_ENABLED` (`0x8622`), `SIZE` (`0x8623`), `STRIDE` (`0x8624`), `TYPE` (`0x8625`), `NORMALIZED` (`0x886A`), `BUFFER_BINDING` (`0x889F`), `POINTER` (`0x8645`)
         - `GL_VIEWPORT` (`0x0BA2`), `GL_SCISSOR_TEST` (`0x0C11`)
         - `GL_BLEND` (`0x0BE2`), `GL_BLEND_SRC_RGB` (`0x80C9`), `GL_BLEND_DST_RGB` (`0x80C8`), `GL_BLEND_SRC_ALPHA` (`0x80CB`), `GL_BLEND_DST_ALPHA` (`0x80CA`), `GL_BLEND_EQUATION_RGB` (`0x8009`), `GL_BLEND_EQUATION_ALPHA` (`0x883D`)
         - `GL_DEPTH_TEST` (`0x0B71`), `GL_STENCIL_TEST` (`0x0B90`), `GL_CULL_FACE` (`0x0B44`)
         - `GL_COLOR_WRITEMASK` (`0x0C23`), `GL_DEPTH_WRITEMASK` (`0x0B72`)
       - Set overlay state: viewport `(0, 0, sw, sh)`, disable scissor/depth/stencil/cull, enable `GL_BLEND` (`SRC_ALPHA, ONE_MINUS_SRC_ALPHA`), `ColorMask(1,1,1,1)`, `DepthMask(0)`.
       - Draw crisp dark outer crosshair/pointer + bright inner fill (white when idle, cyan/amber when `pressed`) sized ~`14x14` px at `(norm_x * sw, (1.0f - norm_y) * sh)` in GL NDC using `p_glDrawArrays(GL_TRIANGLES, ...)` directly.
       - Restore all saved GL state in reverse order — critically rebinding saved `attrib0_buf` to `GL_ARRAY_BUFFER` **before** calling `glVertexAttribPointer(0, ...)` and then restoring `GL_ARRAY_BUFFER` to `prev_array_buf` and `GL_VERTEX_ARRAY_BINDING` to `prev_vao` and `GL_FRAMEBUFFER` to `prev_fb`.
     - Call `draw_cursor_overlay(sw, sh)` in `m3_eglSwapBuffers` (`src/graphics/egl_gles_m3.c:1390`) **immediately before** `capture_frame_from_bound_ctx(sw, sh, idx)`.
     - Destroy `g_cursor_prog` and `g_cursor_vbo` inside `m3_graphics_shutdown` while the Mesa/SDL context is still current (`src/graphics/egl_gles_m3.c:1938-1970`) and zero all cursor handles.
- **MIRROR**: `src/graphics/egl_gles_m3.c:356-476` (`host_gles_symbol`), `lines 1388-1396` (`m3_eglSwapBuffers`), `lines 1936-1974` (`m3_graphics_shutdown`).
- **IMPORTS**: None new (`#include <GLES2/gl2.h>` MUST NOT be added).
- **GOTCHA**: On Mesa Surfaceless (`M3_BACKEND_MESA_SURFACELESS`), guest renders into `tls_active_fbo` (not FBO `0`); binding `tls_active_fbo` before `draw_cursor_overlay` ensures both SDL2 and Mesa Surfaceless receive the cursor pixels and `m3_graphics_read_last_frame_rgba()` captures them. Also check `g_cursor_prog` creation against the currently bound context (if context changes, recreate or keep single shared/rebuilt program).
- **VALIDATE**: Build and run `talos_graphics_tests`.

### Task 5: Real 104-Byte ARM `ASensorEvent` NDK Queue & Decoupled Provider
- **ACTION**: Update `include/loader/ndk_runtime.h` and `src/stubs/ndk_stubs_m1.c`.
- **IMPLEMENT**:
  1. In `include/loader/ndk_runtime.h`, declare the decoupled sensor provider callback (so `talos_loader` never depends on `talos_input`):
     ```c
     typedef int (*ndk_sensor_provider_fn)(int sensor_type, float *out_xyz, int64_t *out_timestamp_ns);
     void ndk_sensor_set_provider(ndk_sensor_provider_fn fn);
     ```
  2. In `src/stubs/ndk_stubs_m1.c`:
     - Define exact 32-bit ARM NDK `ASensorEvent` (104 bytes) with compile-time layout checks:
       ```c
       typedef struct {
           float   x, y, z;
           int8_t  status;
           uint8_t reserved[3];
       } talos_asensor_vector_t;

       typedef struct {
           int32_t version;       /* +0x00: sizeof(ASensorEvent) == 104 */
           int32_t sensor;        /* +0x04 */
           int32_t type;          /* +0x08: 1=accel, 4=gyro, 9=gravity */
           int32_t reserved0;     /* +0x0c */
           int64_t timestamp;     /* +0x10: nanoseconds */
           union {
               float                  data[16];
               talos_asensor_vector_t vector;
               talos_asensor_vector_t acceleration;
               talos_asensor_vector_t gyro;
           };                     /* +0x18 .. +0x58 (64 bytes) */
           uint32_t flags;        /* +0x58 */
           int32_t  reserved1[3]; /* +0x5c .. +0x68 */
       } talos_asensor_event_t;

       _Static_assert(sizeof(talos_asensor_event_t) == 104, "ARM ASensorEvent must be 104 bytes");
       _Static_assert(offsetof(talos_asensor_event_t, timestamp) == 0x10, "timestamp offset");
       _Static_assert(offsetof(talos_asensor_event_t, data) == 0x18, "data offset");
       ```
     - Replace `stub_ASensor*` (`lines 871-888`) with real `ndk_ASensor*` implementations:
       - Static descriptors for `TYPE_ACCELEROMETER (1)`, `TYPE_GYROSCOPE (4)`, `TYPE_GRAVITY (9)` with realistic `getName`, `getVendor`, `getType`, `getResolution` (`ABI_SOFTFP`), `getMinDelay` (`10000` us), `getFifoMaxEventCount` (`0`), `getFifoReservedEventCount` (`0`), `getStringType`, `getReportingMode` (`0` = continuous), `isWakeUpSensor` (`0`).
       - `ASensorManager_getInstance()` / `ASensorManager_getInstanceForPackage(const char *)`: return `&g_sensor_mgr`.
       - `ASensorManager_getDefaultSensor(mgr, type)`: return matching descriptor for types `1`, `4`, `9` (or `NULL`).
       - `ASensorManager_getSensorList(mgr, const void *const **list)`: populate static array pointer and return count (`3`).
       - `ASensorManager_createEventQueue` / `destroyEventQueue`: allocate queue holding `enabled_mask`, `rate_us[16]`, `looper`, `ident`, `callback`, `user_data`.
       - `ASensorEventQueue_enableSensor`, `disableSensor`, `registerSensor`, `setEventRate`, `hasEvents`, `getEvents`: when any enabled sensor has a provider (`g_sensor_provider` or default resting `(0,0,9.81)` accel / `(0,0,0)` gyro), `hasEvents` returns `1` and `getEvents(q, out_events, count)` fills up to `count` 104-byte `talos_asensor_event_t` structs (1 per enabled sensor per poll, rate-limited or immediate on first poll) and returns the count written.
     - Register all symbols (including the 7 previously missing ones: `ASensorManager_getInstanceForPackage`, `ASensor_getFifoMaxEventCount`, `ASensor_getFifoReservedEventCount`, `ASensor_getStringType`, `ASensor_getReportingMode`, `ASensor_isWakeUpSensor`, `ASensorEventQueue_registerSensor`) in `k_ndk_m1`.
- **MIRROR**: `src/stubs/ndk_stubs_m1.c:871-973` (`k_ndk_m1` sorted alphabetical order + `ABI_SOFTFP` on float-returning `ASensor_getResolution`).
- **IMPORTS**: `<stddef.h>` for `offsetof`.
- **GOTCHA**: Check `g_sensor_provider` atomically (`__atomic_load_n`) because NDK sensor queues may be polled from a Unity/NativeActivity worker thread while `talos_app` sets/clears the provider on the main thread. Never use `sizeof(long)` for `timestamp` — explicitly `int64_t`.
- **VALIDATE**: Build and run `talos_ndk_tests`.

### Task 6: Java `SensorManager` / `Sensor` / `SensorEvent` / `SensorEventListener` Dispatch
- **ACTION**: Update `src/jni/android_classes_m2.hpp`, `src/jni/android_classes_m2.cpp`, `src/jni/jni_bridge_m2.cpp`, and `src/jni/native_activity_m2.cpp`.
- **IMPLEMENT**:
  1. In `src/jni/android_classes_m2.hpp`:
     - Add `int (*poll_sensor_sample)(int sensor_type, float *out_xyz, int64_t *out_timestamp_ns) = nullptr;` to `M2RuntimeState`.
     - Declare `void m2_dispatch_sensor_samples(jnivm::ENV *env);`.
  2. In `src/jni/android_classes_m2.cpp`:
     - Copy `cfg->poll_sensor_sample` into `M2RuntimeState` during `jni_m2_init` (and clear in `m2_runtime_reset_state`).
     - Update `JavaPackageManager::hasSystemFeature` (`lines 852-867`) to return `JNI_TRUE` for `"android.hardware.sensor.accelerometer"` and `"android.hardware.sensor.gyroscope"`.
     - Update `JavaContext::getSystemService` (`lines 1215-1225`) to return `JavaSensorManager` for `"sensor"`, and hook `Context.SENSOR_SERVICE = "sensor"` in `hook_android_framework`.
     - Implement C++ JNI classes in `android_classes_m2.cpp`:
       - `JavaSensor` (`android/hardware/Sensor`): `TYPE_ACCELEROMETER=1`, `TYPE_GYROSCOPE=4`, `TYPE_GRAVITY=9`, `getType()`, `getName()`, `getVendor()`, `getResolution()`, `getMaximumRange()`, `getMinDelay()`, `getPower()`.
       - `JavaSensorEvent` (`android/hardware/SensorEvent`): fields `values` (`[F`, length 3), `sensor` (`android/hardware/Sensor`), `accuracy` (`I`, default `3` = `SENSOR_STATUS_ACCURACY_HIGH`), `timestamp` (`J`).
       - `JavaSensorManager` (`android/hardware/SensorManager`): `SENSOR_DELAY_FASTEST=0`, `SENSOR_DELAY_GAME=1`, `SENSOR_DELAY_UI=2`, `SENSOR_DELAY_NORMAL=3`, `getDefaultSensor(jint type)`, `getSensorList(jint type)` (returns `JavaArrayList` of `JavaSensor`s), `registerListener(listener, sensor, rate)` (3-arg and 4-arg overloads), `unregisterListener(listener)` (1-arg and 2-arg overloads). Store active `(listener, sensor_type)` registrations in `M2RuntimeState` protected by a `std::mutex`.
     - Implement `m2_dispatch_sensor_samples(jnivm::ENV *env)`:
       - For each active listener registration, query `s.poll_sensor_sample(type, xyz, &ts_ns)` (falling back to resting `(0, 0, 9.81f)` / `(0, 0, 0)` if `poll_sensor_sample` is null so Java `SensorEventListener` tests work standalone too).
       - Construct/reuse `JavaSensorEvent` with `values[0..2] = xyz[0..2]`, `sensor`, `accuracy = 3`, `timestamp = ts_ns`, and invoke `onSensorChanged(Landroid/hardware/SensorEvent;)V` on the listener object via `JNIEnv` inside `PushLocalFrame(16)` + `clear_pending_jni_exception`.
  3. Call `m2_dispatch_sensor_samples(env.get())` once per frame in `src/jni/jni_bridge_m2.cpp` (before `m_render->invoke`) and in `src/jni/native_activity_m2.cpp` (inside the main loop when `env` is available via `jni_m2_get_jnienv_softfp()` or `jnivm::ENV`).
- **MIRROR**: `src/jni/android_classes_m2.cpp:852-867` (`hasSystemFeature`), `lines 1215-1225` (`getSystemService`), `lines 2059-2175` (`InputDevice` / `Context` hooking).
- **IMPORTS**: `<mutex>`, `<vector>`.
- **GOTCHA**: Use `clear_pending_jni_exception` after calling `onSensorChanged` so a guest listener throwing or stubbing out does not abort the frame loop. Also guard listener vector iteration by copying active registrations under the mutex before calling into guest JNI (listeners might call `unregisterListener` inside `onSensorChanged`).
- **VALIDATE**: Build and run `talos_runtime_tests` and `talos_ndk_tests`.

### Task 7: Wire Providers, `[input.*]` Config Support & CLI Flags in `talos_app`
- **ACTION**: Update `include/loader/talos_app.h` and `src/loader/talos_app.c` (plus `talos_config.c` / `talos_config.h` if Plan 1 has already been landed when executing).
- **IMPLEMENT**:
  1. In `include/loader/talos_app.h`, add `const m5_control_profile_t *control_profile;` to `talos_game_profile_t`.
  2. In `src/loader/talos_app.c`:
     - Add CLI convenience flags in `print_usage` and the `argv` loop:
       - `--cursor-hotkey <btn>` (e.g. `l3`, `r3`, `select+x`, `guide`) -> enables virtual cursor in `m5_control_profile_t` with that toggle button/chord.
       - `--accel-stick left|right|none` -> binds the chosen stick to `M5_STICK_SENSOR_ACCEL` (`max_tilt_g = 1.0f`) and enables `sensor.accel_enabled = 1`.
     - Copy `profile->control_profile` (if provided) into a mutable `m5_control_profile_t ctrl_prof`, apply CLI overrides, and attach `&ctrl_prof` to `m5_cfg.control_profile`.
     - If Plan 1's `talos_config` module exists at execution time, parse `[input]`, `[input.cursor]`, `[input.sensors]`, `[input.layer.<name>]` sections directly into `m5_control_profile_t`; otherwise keep `ctrl_prof` cleanly populated from `profile->control_profile` + CLI flags so Plan 2 builds and tests 100% independently of Plan 1.
     - Register a `talos_frame_poll(int *out_quit_requested)` helper in `talos_app.c` as `cfg.on_frame_poll` when `use_m5` is active:
       ```c
       static void talos_frame_poll(int *out_quit_requested) {
           m5_input_poll_sdl_events(out_quit_requested);
           int vis = 0, pressed = 0;
           float nx = 0.5f, ny = 0.5f;
           m5_input_get_cursor_state(&vis, &nx, &ny, &pressed);
           m3_graphics_set_cursor(vis, nx, ny, pressed);
       }
       ```
     - Register `ndk_sensor_set_provider(m5_input_get_sensor_sample)` and `cfg.poll_sensor_sample = m5_input_get_sensor_sample` when `use_m5` is active; clear `ndk_sensor_set_provider(NULL)` in `cleanup_all`.
- **MIRROR**: `src/loader/talos_app.c:310-400, 533-574` (`m5_cfg` setup and `cfg` callback wiring).
- **IMPORTS**: `"loader/m3_graphics.h"`, `"loader/m5_input.h"`, `"loader/ndk_runtime.h"` (all already included in `talos_app.c` / `talos_app.h`).
- **GOTCHA**: When `use_m3` is enabled without `use_m5` (`--no-input`), `cfg.on_frame_poll` stays `m3_graphics_poll_events`. When `use_m5` is enabled, `talos_frame_poll` calls `m5_input_poll_sdl_events` (which drains SDL events) and pushes cursor state to `m3_graphics_set_cursor`.
- **VALIDATE**: Build `talos-loader` and run `./build/talos-loader --help` to verify new CLI flags print cleanly.

### Task 8: Unit & Integration Tests (`test_m5_input.cpp`, `test_m3_graphics.cpp`, `test_ndk_runtime.cpp`)
- **ACTION**: Add tests covering every new capability across the 3 existing test suites.
- **IMPLEMENT**:
  1. `tests/test_m5_input.cpp`:
     - `test_m5_multitouch_8_pointers`: push 4 simultaneous touches (`ptr 0, 1, 64, 65`), verify `ACTION_DOWN` -> `ACTION_POINTER_DOWN` (`pointer_count == 2, 3, 4` and `(action >> 8) & 0xFF` index), lift middle pointer `64` and verify `ACTION_POINTER_UP` still has `pointer_count == 4` and correct `actionIndex`, followed by `MOVE` having `pointer_count == 3`, and verify physical IDs never collide with virtual IDs `64..79`.
     - `test_m5_layers_buttons_swipes_and_sticks`: configure a `m5_control_profile_t` with Layer 0 (Button `A` -> `TOUCH_TAP`, `X` -> `SWIPE`, `L1` -> `LAYER_HOLD(1)`, Left Stick -> `TOUCH_JOYSTICK`, Right Stick -> `TOUCH_DRAG`) and Layer 1 (`A` -> `KEY(KEYCODE_BUTTON_Y)`). Simulate button press, `m5_input_tick(16)` progression for swipe & drag, hold `A` touch then hold `L1` layer switch and assert stuck virtual touch emits `ACTION_UP`/`ACTION_POINTER_UP`.
     - `test_m5_cursor_and_sensors`: toggle cursor via `toggle_btn`, move stick across `m5_input_tick(100)`, assert `m5_input_get_cursor_state` moves within `[0,1]`, press `A` -> touch down/up at scaled `(nx*w, ny*h)`, press `B` -> `KEYCODE_BACK`; configure `M5_STICK_SENSOR_ACCEL` and `M5_STICK_SENSOR_GYRO` and verify `m5_input_get_sensor_sample` values.
  2. `tests/test_m3_graphics.cpp`:
     - `test_m3_cursor_overlay_and_state_restore`: on `M3_BACKEND_MESA_SURFACELESS` with `capture_last_rgba = 1`, draw guest clear + quad (with client-memory attrib `0` AND VBO-backed attrib `0` + scissor test enabled), call `m3_graphics_set_cursor(1, 0.1f, 0.1f, 1)`, swap buffers, verify `m3_graphics_get_draw_count()` did **not** include the cursor draw, verify pixels at `(0.1*480, 0.1*320)` changed to the cursor color while corner `(4,4)` and center `(240,160)` remain untouched, and verify `glGetError() == 0` + guest GL state (`GL_CURRENT_PROGRAM`, `GL_ARRAY_BUFFER_BINDING`, `GL_SCISSOR_TEST`) is preserved across swap.
  3. `tests/test_ndk_runtime.cpp`:
     - `test_ndk_asensor_104b_and_queue`: verify `ASensorManager_getInstance()`, `getDefaultSensor(1/4/9)`, `createEventQueue`, `enableSensor`, register a test `ndk_sensor_provider_fn`, call `ASensorEventQueue_hasEvents` & `ASensorEventQueue_getEvents`, and inspect raw 104-byte offsets (`+0x00 == 104`, `+0x08 == 1`, `+0x10 == ts`, `+0x18 == xyz`). Also test `AMotionEvent_getPointerId`/`getX`/`getY` for index `3` (4-finger event).
     - `test_java_sensor_manager_dispatch`: initialize `jni_m2_init` with a test `poll_sensor_sample`, look up `Context.getSystemService("sensor")`, `SensorManager.getDefaultSensor(1)`, register a mock `SensorEventListener`, call `m2_dispatch_sensor_samples`, and verify `onSensorChanged` received the exact `SensorEvent.values[0..2]` via `read_softfp_float_a` / float array elements.
- **MIRROR**: `tests/test_m5_input.cpp:21-80`, `tests/test_m3_graphics.cpp:208-365`, `tests/test_ndk_runtime.cpp:225-326`.
- **IMPORTS**: Existing test headers.
- **GOTCHA**: Always call `m3_graphics_set_cursor(0, 0, 0, 0)` and `ndk_sensor_set_provider(NULL)` at the end of new tests so test state never leaks into subsequent tests.
- **VALIDATE**: Run full `ctest --test-dir build --output-on-failure`.

---

## Testing Strategy

### Unit Tests
| Test | Input | Expected Output | Edge Case? |
|---|---|---|---|
| `test_m5_multitouch_8_pointers` | 4 simultaneous `DOWN`s + middle `UP` + final `UP` | `DOWN` -> `POINTER_DOWN` (idx 1,2,3) -> `POINTER_UP` (idx 1, count=4) -> `MOVE` (count=3) | Yes (mid-array pointer lift) |
| `test_m5_layers_buttons_swipes_and_sticks` | Held touch on Layer 0 + `LAYER_HOLD` to Layer 1; swipe over 100ms; virtual stick & drag | Held touch emits `UP` before Layer 1 activates; swipe interpolates `MOVE`s; stick emits `DOWN`->`MOVE`->`UP` | Yes (stuck-touch cleanup) |
| `test_m5_cursor_and_sensors` | Toggle cursor, stick deflection + `m5_input_tick`, `A` click, `B` back; stick tilt | Cursor coords clamped to `[0,1]`; `A` taps scaled pixel; `B` emits `KEYCODE_BACK`; accel/gyro match tilt | Yes (clamping at `[0,1]` edges) |
| `test_m3_cursor_overlay_and_state_restore` | `m3_graphics_set_cursor(1, 0.1f, 0.1f, 1)` on Mesa Surfaceless with scissor & VBO bound | Cursor pixels visible at `(48, 32)`; `g_draw_count` unchanged; `glGetError()==0`; guest GL state restored | Yes (ES2/ES3 VAO + client-ptr attrib 0) |
| `test_ndk_asensor_104b_and_queue` | `ASensorManager` + `ASensorEventQueue_getEvents` with custom provider | `sizeof == 104`, `version == 104`, `data[0..2]` at `+0x18`, `timestamp` at `+0x10` | Yes (32-bit ARM struct layout) |
| `test_java_sensor_manager_dispatch` | `Context.getSystemService("sensor")` + `registerListener` + `m2_dispatch_sensor_samples` | `SensorEventListener.onSensorChanged` receives `values[0..2]` | Yes (`hasSystemFeature` + exception safety) |

### Edge Cases Checklist
- [x] Empty / NULL `m5_control_profile_t` (falls back cleanly to 1:1 passthrough)
- [x] Maximum 8 simultaneous pointers (9th pointer ignored without buffer overflow)
- [x] Layer hold/toggle while buttons or virtual sticks are held (stuck touches/keys released)
- [x] Cursor coordinates clamped to `[0.0, 1.0]` across `dt_ms` ticks
- [x] Concurrent access (`g_in_mtx` in `m5_input`, atomic cursor state in `m3_graphics`, atomic sensor provider in `ndk_stubs_m1.c`)
- [x] Guest GLES state preservation when guest uses client-memory vertex arrays vs VBOs vs ES3 VAOs

---

## Validation Commands

### Build & Static Analysis (Compiler Warnings)
```bash
cmake -S . -B build -DTALOS_BUILD_TESTS=ON
cmake --build build -j4
```
EXPECT: Zero errors and zero new warnings under `-Wall -Wextra`.

### Unit Tests
```bash
./build/talos_input_tests
./build/talos_graphics_tests
./build/talos_ndk_tests
./build/talos_runtime_tests
```
EXPECT: All unit tests print `[PASS]` and exit `0`.

### Full Test Suite
```bash
ctest --test-dir build --output-on-failure
```
EXPECT: 100% pass rate across all CTest targets (`talos_abi_tests`, `talos_runtime_tests`, `talos_graphics_tests`, `talos_audio_tests`, `talos_input_tests`, `talos_ndk_tests`).

### Manual Validation
- [ ] Run `./build/talos-loader --help` and confirm `--cursor-hotkey` and `--accel-stick` appear under Audio / Input options.
- [ ] Verify `CMakeLists.txt` DAG: confirm `talos_loader` and `talos_graphics` have zero references to `m5_input_*` (`nm` / link check succeeds without `talos_input` linked into `talos_graphics_tests` or `talos_ndk_tests`).

---

## Acceptance Criteria
- [ ] All 8 tasks completed across the listed files
- [ ] All validation commands and CTest targets pass with zero regressions
- [ ] `talos_loader` and `talos_graphics` have zero compile/link dependency on `talos_input`
- [ ] `ASensorEvent` compile-time `_Static_assert` checks (`sizeof == 104`, `timestamp == 0x10`, `data == 0x18`) pass
- [ ] Unity `on_filter_input` parity fixed in `src/jni/jni_bridge_m2.cpp`
- [ ] Multi-touch expanded to `M2_INPUT_MAX_POINTERS == 8` end-to-end (`m2_input_event_t`, `m5_input`, `ndk_stubs_m1`, `JavaMotionEvent`)
- [ ] Cursor overlay renders on Mesa Surfaceless (`m3_graphics_read_last_frame_rgba`) without inflating `g_draw_count` or corrupting guest GL state

## Completion Checklist
- [ ] Code follows discovered C11 / C++17 patterns and naming (`m5_*`, `m3_*`, `ndk_*`, `Java*`)
- [ ] Error handling matches codebase style (`fprintf(stderr, ...)` + non-zero rc)
- [ ] Logging follows codebase conventions (`[M5]`, `[M5-CURSOR]`, `[M3]`)
- [ ] Tests follow `TEST_CHECK` and `f2u`/`u2f`/`read_softfp_float_a` patterns
- [ ] No hardcoded game-specific paths or coordinates
- [ ] No scope creep beyond the `NOT Building` boundary
- [ ] Self-contained — no questions needed during implementation

## Risks
| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| Guest GLES context corrupts or breaks after `draw_cursor_overlay` due to missing state save/restore (e.g., ES3 VAO or client-side attrib `0` pointer) | Medium | High | Save/restore `GL_VERTEX_ARRAY_BINDING` (ES3), `GL_ARRAY_BUFFER_BINDING`, attrib `0` `BUFFER_BINDING` before `glVertexAttribPointer`, scissor, blend, and masks; test on both client-memory and VBO-bound draws in `test_m3_graphics.cpp`. |
| `m5_input_poll_sdl_events` vs `m5_input_tick` double-ticking or zero `dt_ms` | Low | Medium | Track `g_last_tick_ms` internally in `m5_input_poll_sdl_events` using `SDL_GetTicks()` (clamped `0..100ms`), and keep `m5_input_tick(dt_ms)` explicit for unit tests. |
| `ASensorEvent` struct mismatch on 32-bit ARM vs 64-bit host test builds | Medium | High | Use fixed-width types (`int32_t`, `int64_t`, `uint32_t`, `float`) and enforce exact layout via `_Static_assert(sizeof == 104)` and `offsetof` checks. |
| Plan 1 (`talos_config`) not yet merged when Plan 2 is implemented | Medium | Low | Keep `m5_control_profile_t` pure C in `m5_input.h`; wire `[input.*]` parsing cleanly if `talos_config` exists, and expose `--cursor-hotkey` / `--accel-stick` + `talos_game_profile_t.control_profile` independently. |

## Notes
- Keeping `m5_control_profile_t` independent of `talos_config` ensures Plan 2 can be implemented, compiled, and verified completely on its own, while dropping straight into `[input.*]` config loading once Plan 1 is present.
- Remember the `g++ 8` `pcs("aapcs")` quirk on function pointer typedefs when writing ARM unit tests in `tests/test_ndk_runtime.cpp` and `tests/test_m3_graphics.cpp` (use `u2f`/`f2u` bit-casting helpers rather than calling float-returning function pointers directly with `float` types).
