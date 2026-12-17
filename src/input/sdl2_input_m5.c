#include "loader/m5_input.h"
#include "loader/talos_defaults.h"

#include <SDL.h>
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define M5_MAX_CONTROLLERS 4
#define M5_EVENT_QUEUE_CAP 128

static pthread_mutex_t   g_in_mtx = PTHREAD_MUTEX_INITIALIZER;
static int               g_initialized = 0;
static m5_input_config_t g_cfg;
static char g_gamepad_name[128] = "Generic Gamepad";
static int               g_sdl_owned = 0;

static SDL_GameController *g_controllers[M5_MAX_CONTROLLERS];
static SDL_JoystickID      g_ctrl_ids[M5_MAX_CONTROLLERS];
static int                 g_ctrl_count = 0;

/* Live state snapshot of the primary gamepad (device_id = 1) */
static float g_axes[M2_INPUT_MAX_AXES];
static int   g_dpad_dir[4] = {0, 0, 0, 0}; /* up, down, left, right */
static int   g_btn_start_held = 0;
static int   g_btn_select_held = 0;
static int   g_l2_digital = 0;
static int   g_r2_digital = 0;
static int   g_mouse_down = 0;

/* Multi-pointer touch table: active entries are kept packed at [0..g_touch_count) */
typedef struct {
    int32_t id;
    float   x;
    float   y;
} m5_touch_slot_t;

static m5_touch_slot_t g_touches[M2_INPUT_MAX_POINTERS];
static int             g_touch_count = 0;

/* Keyboard virtual stick state */
static int   g_kb_wasd[4] = {0, 0, 0, 0}; /* w, s, a, d */

static m2_input_event_t g_queue[M5_EVENT_QUEUE_CAP];
static size_t           g_q_head = 0;
static size_t           g_q_tail = 0;
static size_t           g_q_count = 0;

static int              g_focus_pending = 0;
static int              g_focus_value = 1;
static m5_input_stats_t g_stats;

/* --------------------------------------------------------------------------
 * Control-profile engine state
 * -------------------------------------------------------------------------- */
#define M5_VIRT_POINTER_SLOTS (M5_VIRT_POINTER_ID_MAX - M5_VIRT_POINTER_ID_BASE + 1)
#define M5_CURSOR_SLOT_INDEX  (M5_VIRT_POINTER_SLOTS - 1) /* pointer id 79 */
#define M5_CURSOR_LOG_INTERVAL_MS 250u
#define M5_STICK_EPS 1e-4f

typedef enum {
    M5_VOWNER_NONE = 0,
    M5_VOWNER_BUTTON_TOUCH,
    M5_VOWNER_BUTTON_SWIPE,
    M5_VOWNER_STICK,
    M5_VOWNER_CURSOR
} m5_vowner_t;

typedef struct {
    int         active;
    m5_vowner_t owner;
    int         owner_id;
    float       px;
    float       py;
} m5_vslot_t;

typedef struct {
    int      active;
    int      button;
    float    x0, y0;
    float    x1, y1;
    uint32_t elapsed_ms;
    uint32_t duration_ms;
} m5_swipe_state_t;

typedef struct {
    int                pressed;
    m5_button_binding_t binding; /* action applied on press, NONE when inactive */
    int                keycode_emitted;
    int32_t            key_source;
    int                touch_slot;
} m5_btn_state_t;

typedef struct {
    float x;
    float y;
    int   touch_down;
    int   slot;
    float drag_nx;
    float drag_ny;
} m5_stick_runtime_t;

static m5_control_profile_t g_profile;
static int                  g_profile_loaded = 0;
static uint8_t              g_layer_active[M5_MAX_LAYERS];
static int                  g_layer_hold_count[M5_MAX_LAYERS];
static int                  g_layer_toggled[M5_MAX_LAYERS];
static m5_vslot_t           g_vslots[M5_VIRT_POINTER_SLOTS];
static m5_swipe_state_t     g_swipes[M5_BTN_COUNT];
static m5_btn_state_t       g_button_state[M5_BTN_COUNT];
static m5_stick_runtime_t   g_stick_rt[M5_MAX_STICKS];
static uint32_t             g_last_tick_ms = 0;

/* Cursor runtime */
static int      g_cursor_visible = 0;
static int      g_cursor_pressed = 0;
static float    g_cursor_nx = 0.5f;
static float    g_cursor_ny = 0.5f;
static int      g_cursor_back_down = 0;
static int      g_cursor_hotkey_armed = 0;
static int      g_cursor_log_started = 0;
static uint32_t g_cursor_last_log_ms = 0;

/* Sensor runtime (one sample store per sensor type) */
static float   g_sensor_accel_target[3];
static float   g_sensor_accel_out[3];
static float   g_sensor_gyro_target[3];
static float   g_sensor_gyro_out[3];
static float   g_sensor_override_accel[3];
static float   g_sensor_override_gyro[3];
static float   g_sensor_override_gravity[3];
static int     g_sensor_has_accel_override = 0;
static int     g_sensor_has_gyro_override = 0;
static int     g_sensor_has_gravity_override = 0;
static int64_t g_sensor_accel_ts_ns = 0;
static int64_t g_sensor_gyro_ts_ns = 0;
static int64_t g_sensor_gravity_ts_ns = 0;

static int64_t current_event_time_ms(void) {
    return (int64_t)SDL_GetTicks();
}

static void enqueue_locked(const m2_input_event_t *ev) {
    if (g_q_count >= M5_EVENT_QUEUE_CAP) {
        /* Drop oldest event to keep most recent input responsive */
        g_q_head = (g_q_head + 1u) % M5_EVENT_QUEUE_CAP;
        g_q_count--;
    }
    g_queue[g_q_tail] = *ev;
    g_q_tail = (g_q_tail + 1u) % M5_EVENT_QUEUE_CAP;
    g_q_count++;
    if (ev->type == M2_INPUT_KEY) {
        g_stats.key_events_queued++;
    } else if (ev->type == M2_INPUT_MOTION) {
        if ((ev->source & M5_SOURCE_TOUCHSCREEN) == M5_SOURCE_TOUCHSCREEN) {
            g_stats.touch_events_queued++;
        } else {
            g_stats.motion_events_queued++;
        }
    }
}

static float apply_deadzone(float raw, float dz) {
    if (dz <= 0.0f) return raw;
    float a = fabsf(raw);
    if (a < dz) return 0.0f;
    float scaled = (a - dz) / (1.0f - dz);
    if (scaled > 1.0f) scaled = 1.0f;
    return raw < 0.0f ? -scaled : scaled;
}

static void push_key_locked(int32_t device_id, int32_t source, int32_t action,
                            int32_t keycode, int32_t meta) {
    m2_input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = M2_INPUT_KEY;
    ev.device_id = device_id;
    ev.source = source;
    ev.action = action;
    ev.keycode = keycode;
    ev.meta_state = meta;
    ev.event_time_ms = current_event_time_ms();
    enqueue_locked(&ev);
}

static void push_joy_motion_locked(int32_t device_id) {
    int64_t now = current_event_time_ms();
    if (g_q_count > 0) {
        size_t last_idx = (g_q_tail + M5_EVENT_QUEUE_CAP - 1u) % M5_EVENT_QUEUE_CAP;
        m2_input_event_t *tail = &g_queue[last_idx];
        if (tail->type == M2_INPUT_MOTION &&
            tail->device_id == device_id &&
            tail->source == M5_SOURCE_JOYSTICK &&
            tail->action == M5_ACTION_MOVE) {
            /* Coalesce consecutive joystick updates into one MotionEvent snapshot */
            memcpy(tail->axes, g_axes, sizeof(tail->axes));
            tail->event_time_ms = now;
            return;
        }
    }
    m2_input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = M2_INPUT_MOTION;
    ev.device_id = device_id;
    ev.source = M5_SOURCE_JOYSTICK;
    ev.action = M5_ACTION_MOVE;
    ev.pointer_count = 1;
    ev.event_time_ms = now;
    memcpy(ev.axes, g_axes, sizeof(ev.axes));
    enqueue_locked(&ev);
}

static int find_touch_locked(int32_t pointer_id) {
    for (int i = 0; i < g_touch_count; i++) {
        if (g_touches[i].id == pointer_id) return i;
    }
    return -1;
}

/* Emit a MotionEvent snapshot of every active pointer with the given action. */
static void emit_touch_locked(int32_t action) {
    if (g_touch_count <= 0) return;
    m2_input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = M2_INPUT_MOTION;
    ev.device_id = 0;
    ev.source = M5_SOURCE_TOUCHSCREEN;
    ev.action = action;
    ev.pointer_count = g_touch_count;
    for (int i = 0; i < g_touch_count; i++) {
        ev.pointer_ids[i] = g_touches[i].id;
        ev.x[i] = g_touches[i].x;
        ev.y[i] = g_touches[i].y;
    }
    ev.axes[M5_AXIS_X] = g_touches[0].x;
    ev.axes[M5_AXIS_Y] = g_touches[0].y;
    ev.tool_type = 1; /* TOOL_TYPE_FINGER */
    ev.event_time_ms = current_event_time_ms();
    enqueue_locked(&ev);
}

/* Feed one pointer transition into the multi-pointer touch table. Callers pass
 * an unpacked action; Android ACTION_POINTER_DOWN/UP packing, pointer
 * compaction, and the M2_INPUT_MAX_POINTERS cap are derived from table state. */
static int push_touch_locked(int32_t action, int32_t pointer_id, float x, float y) {
    int masked = action & M5_ACTION_MASK;
    int idx = find_touch_locked(pointer_id);

    if (masked == M5_ACTION_DOWN || masked == M5_ACTION_POINTER_DOWN) {
        if (idx >= 0) {
            /* Same pointer id pressed again: refresh position only. */
            g_touches[idx].x = x;
            g_touches[idx].y = y;
            emit_touch_locked(g_touch_count == 1 ? M5_ACTION_DOWN : M5_ACTION_MOVE);
            return 1;
        }
        if (g_touch_count >= M2_INPUT_MAX_POINTERS) return 0; /* drop 9th+ pointer */
        int slot = g_touch_count++;
        g_touches[slot].id = pointer_id;
        g_touches[slot].x = x;
        g_touches[slot].y = y;
        int32_t packed = (slot == 0)
                             ? M5_ACTION_DOWN
                             : (M5_ACTION_POINTER_DOWN |
                                ((int32_t)slot << M5_ACTION_POINTER_INDEX_SHIFT));
        emit_touch_locked(packed);
        return 1;
    }

    if (masked == M5_ACTION_MOVE) {
        if (idx < 0) return 0;
        g_touches[idx].x = x;
        g_touches[idx].y = y;
        emit_touch_locked(M5_ACTION_MOVE);
        return 1;
    }

    if (masked == M5_ACTION_UP || masked == M5_ACTION_POINTER_UP) {
        if (idx < 0) return 0;
        g_touches[idx].x = x;
        g_touches[idx].y = y;
        if (g_touch_count == 1) {
            emit_touch_locked(M5_ACTION_UP);
            g_touch_count = 0;
            return 1;
        }
        int32_t packed = M5_ACTION_POINTER_UP |
                         ((int32_t)idx << M5_ACTION_POINTER_INDEX_SHIFT);
        emit_touch_locked(packed); /* lifted pointer still reported at idx */
        for (int i = idx; i < g_touch_count - 1; i++) {
            g_touches[i] = g_touches[i + 1];
        }
        g_touch_count--;
        return 1;
    }

    if (masked == M5_ACTION_CANCEL) {
        if (g_touch_count <= 0) return 0;
        emit_touch_locked(M5_ACTION_CANCEL);
        g_touch_count = 0;
        return 1;
    }
    return 0;
}

/* SDL finger ids map into the physical pointer id range 0..31. */
static int32_t map_sdl_finger_id(Sint64 finger_id) {
    return M5_PHYS_POINTER_ID_BASE + (int32_t)((uint64_t)finger_id & 31u);
}

static void update_hat_axes_locked(int32_t device_id) {
    float hx = (float)(g_dpad_dir[3] - g_dpad_dir[2]);
    float hy = (float)(g_dpad_dir[1] - g_dpad_dir[0]);
    g_axes[M5_AXIS_HAT_X] = hx;
    g_axes[M5_AXIS_HAT_Y] = hy;
    push_joy_motion_locked(device_id);
}

static void open_controller_index(int index) {
    if (!SDL_IsGameController(index)) return;
    SDL_JoystickID jid = SDL_JoystickGetDeviceInstanceID(index);
    pthread_mutex_lock(&g_in_mtx);
    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) {
        if (g_controllers[i] && g_ctrl_ids[i] == jid) {
            pthread_mutex_unlock(&g_in_mtx);
            return;
        }
    }
    int has_slot = 0;
    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) {
        if (!g_controllers[i]) {
            has_slot = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_in_mtx);
    if (!has_slot) return;

    SDL_GameController *gc = SDL_GameControllerOpen(index);
    if (!gc) return;

    SDL_JoystickID opened_jid = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
    const char *cname = SDL_GameControllerName(gc);

    pthread_mutex_lock(&g_in_mtx);
    int dup = 0;
    int slot = -1;
    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) {
        if (g_controllers[i] && g_ctrl_ids[i] == opened_jid) {
            dup = 1;
            break;
        }
        if (!g_controllers[i] && slot < 0) {
            slot = i;
        }
    }
    if (dup || slot < 0) {
        pthread_mutex_unlock(&g_in_mtx);
        SDL_GameControllerClose(gc);
        return;
    }
    g_controllers[slot] = gc;
    g_ctrl_ids[slot] = opened_jid;
    g_ctrl_count++;
    g_stats.controller_count = (uint32_t)g_ctrl_count;
    pthread_mutex_unlock(&g_in_mtx);

    printf("[M5] Opened SDL GameController[%d]: \"%s\"\n",
           slot, cname ? cname : "Unknown");
}

static void close_controller_id(SDL_JoystickID jid) {
    SDL_GameController *to_close = NULL;
    pthread_mutex_lock(&g_in_mtx);
    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) {
        if (g_controllers[i] && g_ctrl_ids[i] == jid) {
            to_close = g_controllers[i];
            g_controllers[i] = NULL;
            g_ctrl_ids[i] = -1;
            if (g_ctrl_count > 0) g_ctrl_count--;
            g_stats.controller_count = (uint32_t)g_ctrl_count;
            break;
        }
    }
    if (to_close && g_ctrl_count == 0) {
        if (g_btn_start_held) {
            g_btn_start_held = 0;
            push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, M5_ACTION_UP, M5_KEYCODE_BUTTON_START, 0);
        }
        if (g_btn_select_held) {
            g_btn_select_held = 0;
            push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, M5_ACTION_UP, M5_KEYCODE_BUTTON_SELECT, 0);
        }
        if (g_l2_digital) {
            g_l2_digital = 0;
            push_key_locked(1, M5_SOURCE_GAMEPAD, M5_ACTION_UP, M5_KEYCODE_BUTTON_L2, 0);
        }
        if (g_r2_digital) {
            g_r2_digital = 0;
            push_key_locked(1, M5_SOURCE_GAMEPAD, M5_ACTION_UP, M5_KEYCODE_BUTTON_R2, 0);
        }
        const int dpad_kcs[4] = {
            M5_KEYCODE_DPAD_UP, M5_KEYCODE_DPAD_DOWN,
            M5_KEYCODE_DPAD_LEFT, M5_KEYCODE_DPAD_RIGHT
        };
        int any_dpad = 0;
        for (int d = 0; d < 4; d++) {
            if (g_dpad_dir[d]) {
                g_dpad_dir[d] = 0;
                any_dpad = 1;
                push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, M5_ACTION_UP, dpad_kcs[d], 0);
            }
        }
        int any_axis = any_dpad;
        for (int a = 0; a < M2_INPUT_MAX_AXES; a++) {
            if (g_axes[a] != 0.0f) {
                any_axis = 1;
                g_axes[a] = 0.0f;
            }
        }
        if (any_axis) {
            push_joy_motion_locked(1);
        }
    }
    pthread_mutex_unlock(&g_in_mtx);
    if (to_close) {
        SDL_GameControllerClose(to_close);
    }
}

static int map_sdl_controller_button(Uint8 btn, int *out_dpad_idx) {
    if (out_dpad_idx) *out_dpad_idx = -1;
    switch (btn) {
        case SDL_CONTROLLER_BUTTON_A:             return M5_KEYCODE_BUTTON_A;
        case SDL_CONTROLLER_BUTTON_B:             return M5_KEYCODE_BUTTON_B;
        case SDL_CONTROLLER_BUTTON_X:             return M5_KEYCODE_BUTTON_X;
        case SDL_CONTROLLER_BUTTON_Y:             return M5_KEYCODE_BUTTON_Y;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return M5_KEYCODE_BUTTON_L1;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return M5_KEYCODE_BUTTON_R1;
        case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return M5_KEYCODE_BUTTON_THUMBL;
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return M5_KEYCODE_BUTTON_THUMBR;
        case SDL_CONTROLLER_BUTTON_START:         return M5_KEYCODE_BUTTON_START;
        case SDL_CONTROLLER_BUTTON_BACK:          return M5_KEYCODE_BUTTON_SELECT;
        case SDL_CONTROLLER_BUTTON_GUIDE:         return M5_KEYCODE_BACK;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
            if (out_dpad_idx) *out_dpad_idx = 0;
            return M5_KEYCODE_DPAD_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            if (out_dpad_idx) *out_dpad_idx = 1;
            return M5_KEYCODE_DPAD_DOWN;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
            if (out_dpad_idx) *out_dpad_idx = 2;
            return M5_KEYCODE_DPAD_LEFT;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
            if (out_dpad_idx) *out_dpad_idx = 3;
            return M5_KEYCODE_DPAD_RIGHT;
        default:
            return 0;
    }
}

static m5_button_id_t map_sdl_controller_button_id(Uint8 btn) {
    switch (btn) {
        case SDL_CONTROLLER_BUTTON_A:             return M5_BTN_A;
        case SDL_CONTROLLER_BUTTON_B:             return M5_BTN_B;
        case SDL_CONTROLLER_BUTTON_X:             return M5_BTN_X;
        case SDL_CONTROLLER_BUTTON_Y:             return M5_BTN_Y;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return M5_BTN_L1;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return M5_BTN_R1;
        case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return M5_BTN_L3;
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return M5_BTN_R3;
        case SDL_CONTROLLER_BUTTON_START:         return M5_BTN_START;
        case SDL_CONTROLLER_BUTTON_BACK:          return M5_BTN_SELECT;
        case SDL_CONTROLLER_BUTTON_GUIDE:         return M5_BTN_GUIDE;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:       return M5_BTN_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return M5_BTN_DOWN;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return M5_BTN_LEFT;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return M5_BTN_RIGHT;
        default:                                  return M5_BTN_NONE;
    }
}

static m5_button_id_t canonical_button(m5_button_id_t btn) {
    /* "guide" is an alias of "back": both refer to the Android BACK button. */
    return (btn == M5_BTN_GUIDE) ? M5_BTN_BACK : btn;
}

static m5_stick_mode_t stick_mode_locked(int stick_id) {
    if (!g_profile_loaded) return M5_STICK_PASSTHROUGH;
    if (stick_id < 0 || stick_id >= M5_MAX_STICKS) return M5_STICK_PASSTHROUGH;
    return g_profile.sticks[stick_id].mode;
}

static int logical_button_keycode(m5_button_id_t btn, int *out_dpad_idx) {
    if (out_dpad_idx) *out_dpad_idx = -1;
    switch (canonical_button(btn)) {
        case M5_BTN_A:      return M5_KEYCODE_BUTTON_A;
        case M5_BTN_B:      return M5_KEYCODE_BUTTON_B;
        case M5_BTN_X:      return M5_KEYCODE_BUTTON_X;
        case M5_BTN_Y:      return M5_KEYCODE_BUTTON_Y;
        case M5_BTN_L1:     return M5_KEYCODE_BUTTON_L1;
        case M5_BTN_R1:     return M5_KEYCODE_BUTTON_R1;
        case M5_BTN_L2:     return M5_KEYCODE_BUTTON_L2;
        case M5_BTN_R2:     return M5_KEYCODE_BUTTON_R2;
        case M5_BTN_L3:     return M5_KEYCODE_BUTTON_THUMBL;
        case M5_BTN_R3:     return M5_KEYCODE_BUTTON_THUMBR;
        case M5_BTN_START:  return M5_KEYCODE_BUTTON_START;
        case M5_BTN_SELECT: return M5_KEYCODE_BUTTON_SELECT;
        case M5_BTN_BACK:   return M5_KEYCODE_BACK;
        case M5_BTN_UP:
            if (out_dpad_idx) *out_dpad_idx = 0;
            return M5_KEYCODE_DPAD_UP;
        case M5_BTN_DOWN:
            if (out_dpad_idx) *out_dpad_idx = 1;
            return M5_KEYCODE_DPAD_DOWN;
        case M5_BTN_LEFT:
            if (out_dpad_idx) *out_dpad_idx = 2;
            return M5_KEYCODE_DPAD_LEFT;
        case M5_BTN_RIGHT:
            if (out_dpad_idx) *out_dpad_idx = 3;
            return M5_KEYCODE_DPAD_RIGHT;
        default:            return 0;
    }
}

/* ---------------- Virtual touch pointer pool ---------------- */

static void vptr_release_locked(int slot, int32_t action) {
    if (slot < 0 || slot >= M5_VIRT_POINTER_SLOTS) return;
    m5_vslot_t *vs = &g_vslots[slot];
    if (!vs->active) return;
    int32_t pid = M5_VIRT_POINTER_ID_BASE + slot;
    push_touch_locked(action == M5_ACTION_CANCEL ? M5_ACTION_CANCEL : M5_ACTION_UP,
                      pid, vs->px, vs->py);
    vs->active = 0;
    vs->owner = M5_VOWNER_NONE;
    vs->owner_id = 0;
    vs->px = 0.0f;
    vs->py = 0.0f;
}

static int vptr_alloc_non_cursor_locked(void) {
    /* Reserve the last slot (pointer id 79) for the virtual cursor. */
    for (int slot = 0; slot < M5_CURSOR_SLOT_INDEX; slot++) {
        if (!g_vslots[slot].active) return slot;
    }
    return -1;
}

static int vptr_press_locked(int slot, m5_vowner_t owner, int owner_id, float px, float py) {
    if (slot < 0 || slot >= M5_VIRT_POINTER_SLOTS) return -1;
    if (g_vslots[slot].active) vptr_release_locked(slot, M5_ACTION_UP);
    int32_t pid = M5_VIRT_POINTER_ID_BASE + slot;
    if (!push_touch_locked(M5_ACTION_DOWN, pid, px, py)) return -1;
    g_vslots[slot].active = 1;
    g_vslots[slot].owner = owner;
    g_vslots[slot].owner_id = owner_id;
    g_vslots[slot].px = px;
    g_vslots[slot].py = py;
    return slot;
}

static void vptr_move_locked(int slot, float px, float py) {
    if (slot < 0 || slot >= M5_VIRT_POINTER_SLOTS) return;
    m5_vslot_t *vs = &g_vslots[slot];
    if (!vs->active) return;
    if (fabsf(px - vs->px) < 1e-4f && fabsf(py - vs->py) < 1e-4f) return;
    int32_t pid = M5_VIRT_POINTER_ID_BASE + slot;
    if (!push_touch_locked(M5_ACTION_MOVE, pid, px, py)) return;
    vs->px = px;
    vs->py = py;
}

static int vptr_find_owner_locked(m5_vowner_t owner, int owner_id) {
    for (int slot = 0; slot < M5_VIRT_POINTER_SLOTS; slot++) {
        if (g_vslots[slot].active && g_vslots[slot].owner == owner &&
            g_vslots[slot].owner_id == owner_id) {
            return slot;
        }
    }
    return -1;
}

static void vptr_release_all_locked(void) {
    for (int slot = 0; slot < M5_VIRT_POINTER_SLOTS; slot++) {
        if (!g_vslots[slot].active) continue;
        int32_t pid = M5_VIRT_POINTER_ID_BASE + slot;
        push_touch_locked(M5_ACTION_UP, pid, g_vslots[slot].px, g_vslots[slot].py);
        g_vslots[slot].active = 0;
        g_vslots[slot].owner = M5_VOWNER_NONE;
        g_vslots[slot].owner_id = 0;
    }
    /* Safety net: release any leftover virtual pointer still in the touch table. */
    for (;;) {
        int idx = -1;
        for (int i = 0; i < g_touch_count; i++) {
            if (g_touches[i].id >= M5_VIRT_POINTER_ID_BASE &&
                g_touches[i].id <= M5_VIRT_POINTER_ID_MAX) {
                idx = i;
                break;
            }
        }
        if (idx < 0) break;
        push_touch_locked(M5_ACTION_UP, g_touches[idx].id, g_touches[idx].x, g_touches[idx].y);
    }
}

/* ---------------- Sensor state / reset ---------------- */

static void engine_reset_sensor_state_locked(void) {
    memset(g_sensor_accel_target, 0, sizeof(g_sensor_accel_target));
    memset(g_sensor_accel_out, 0, sizeof(g_sensor_accel_out));
    memset(g_sensor_gyro_target, 0, sizeof(g_sensor_gyro_target));
    memset(g_sensor_gyro_out, 0, sizeof(g_sensor_gyro_out));
    memset(g_sensor_override_accel, 0, sizeof(g_sensor_override_accel));
    memset(g_sensor_override_gyro, 0, sizeof(g_sensor_override_gyro));
    memset(g_sensor_override_gravity, 0, sizeof(g_sensor_override_gravity));
    g_sensor_has_accel_override = 0;
    g_sensor_has_gyro_override = 0;
    g_sensor_has_gravity_override = 0;
    g_sensor_accel_ts_ns = 0;
    g_sensor_gyro_ts_ns = 0;
    g_sensor_gravity_ts_ns = 0;
    if (g_profile_loaded && g_profile.sensor.accel_enabled) {
        g_sensor_accel_target[2] = 9.81f;
        g_sensor_accel_out[2] = 9.81f;
    }
}

static void engine_reset_state_locked(const m5_control_profile_t *profile) {
    vptr_release_all_locked();
    memset(g_swipes, 0, sizeof(g_swipes));
    memset(g_button_state, 0, sizeof(g_button_state));
    for (int i = 0; i < M5_BTN_COUNT; i++) g_button_state[i].touch_slot = -1;
    memset(g_stick_rt, 0, sizeof(g_stick_rt));
    for (int i = 0; i < M5_MAX_STICKS; i++) g_stick_rt[i].slot = -1;
    memset(g_layer_active, 0, sizeof(g_layer_active));
    memset(g_layer_hold_count, 0, sizeof(g_layer_hold_count));
    memset(g_layer_toggled, 0, sizeof(g_layer_toggled));

    memset(&g_profile, 0, sizeof(g_profile));
    g_profile_loaded = 0;
    if (profile) {
        g_profile = *profile;
        if (g_profile.layer_count > M5_MAX_LAYERS) g_profile.layer_count = M5_MAX_LAYERS;
        for (size_t li = 0; li < M5_MAX_LAYERS; li++) {
            m5_layer_profile_t *layer = &g_profile.layers[li];
            if (layer->button_count > M5_MAX_BINDINGS_PER_LAYER) {
                layer->button_count = M5_MAX_BINDINGS_PER_LAYER;
            }
            layer->name[M5_LAYER_NAME_MAX - 1] = '\0';
        }
        if (g_profile.cursor.stick < M5_STICK_LEFT || g_profile.cursor.stick > M5_STICK_DPAD) {
            g_profile.cursor.stick = M5_STICK_LEFT;
        }
        if (!(g_profile.cursor.speed_px_per_sec > 0.0f)) {
            g_profile.cursor.speed_px_per_sec = M5_DEFAULT_CURSOR_SPEED_PX;
        }
        if (g_profile.cursor.speed_px_per_sec > 2000.0f) {
            g_profile.cursor.speed_px_per_sec = 2000.0f;
        }
        if (!(g_profile.sensor.smoothing >= 0.0f)) g_profile.sensor.smoothing = 0.0f;
        if (g_profile.sensor.smoothing > 1.0f) g_profile.sensor.smoothing = 1.0f;
        for (int si = 0; si < M5_MAX_STICKS; si++) {
            if (!(g_profile.sticks[si].max_tilt_g > 0.0f)) {
                g_profile.sticks[si].max_tilt_g = M5_DEFAULT_MAX_TILT_G;
            }
            if (!(g_profile.sticks[si].max_rad_s > 0.0f)) {
                g_profile.sticks[si].max_rad_s = M5_DEFAULT_MAX_RAD_S;
            }
        }
        g_profile_loaded = 1;
        if (g_profile.layer_count > 0) g_layer_active[0] = 1;
    }

    g_cursor_visible = (g_profile_loaded && g_profile.cursor.enabled &&
                        g_profile.cursor.start_active) ? 1 : 0;
    g_cursor_pressed = 0;
    g_cursor_nx = 0.5f;
    g_cursor_ny = 0.5f;
    g_cursor_back_down = 0;
    g_cursor_hotkey_armed = 0;
    g_cursor_log_started = 0;
    g_cursor_last_log_ms = 0;

    g_last_tick_ms = 0;
    engine_reset_sensor_state_locked();
}

/* ---------------- Binding resolution & layer transitions ---------------- */

static int engine_resolve_binding_locked(m5_button_id_t btn, m5_button_binding_t *out) {
    m5_button_id_t cbtn = canonical_button(btn);
    int found = 0;
    int suppress = 0;
    memset(out, 0, sizeof(*out));
    out->button = cbtn;
    if (!g_profile_loaded) {
        out->action = M5_BIND_PASSTHROUGH;
        return 0;
    }
    int count = (int)g_profile.layer_count;
    if (count < 0) count = 0;
    if (count > M5_MAX_LAYERS) count = M5_MAX_LAYERS;
    for (int li = count - 1; li >= 0; li--) {
        if (!g_layer_active[li]) continue;
        const m5_layer_profile_t *layer = &g_profile.layers[li];
        if (layer->suppress_unmapped) suppress = 1;
        if (found) continue;
        size_t n = layer->button_count;
        if (n > M5_MAX_BINDINGS_PER_LAYER) n = M5_MAX_BINDINGS_PER_LAYER;
        for (int bi = (int)n - 1; bi >= 0; bi--) {
            const m5_button_binding_t *b = &layer->buttons[bi];
            if (b->action == M5_BIND_NONE) continue;
            if (b->action < M5_BIND_PASSTHROUGH || b->action > M5_BIND_BLOCK) continue;
            if (canonical_button(b->button) == cbtn) {
                *out = *b;
                out->button = cbtn;
                found = 1;
                break;
            }
        }
    }
    if (found) return 1;
    out->action = suppress ? M5_BIND_BLOCK : M5_BIND_PASSTHROUGH;
    return 0;
}

static void update_dpad_stick_rt_locked(void);

static void engine_recompute_layers_locked(int trigger_btn) {
    uint8_t mask[M5_MAX_LAYERS];
    memset(mask, 0, sizeof(mask));
    int count = g_profile_loaded ? (int)g_profile.layer_count : 0;
    if (count > M5_MAX_LAYERS) count = M5_MAX_LAYERS;
    if (count > 0) mask[0] = 1;
    for (int i = 1; i < count; i++) {
        mask[i] = (g_layer_hold_count[i] > 0 || g_layer_toggled[i]) ? 1 : 0;
    }
    if (memcmp(mask, g_layer_active, sizeof(mask)) == 0) return;

    /* Stuck-touch cleanup: release every active virtual touch immediately. */
    vptr_release_all_locked();
    memset(g_swipes, 0, sizeof(g_swipes));
    for (int si = 0; si < M5_MAX_STICKS; si++) {
        g_stick_rt[si].touch_down = 0;
        g_stick_rt[si].slot = -1;
        if (g_profile_loaded) {
            g_stick_rt[si].drag_nx = g_profile.sticks[si].anchor_x;
            g_stick_rt[si].drag_ny = g_profile.sticks[si].anchor_y;
        }
    }
    g_cursor_pressed = 0;
    if (g_cursor_back_down) {
        push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD,
                        M5_ACTION_UP, M5_KEYCODE_BACK, 0);
        g_cursor_back_down = 0;
    }

    int dpad_cleared = 0;
    for (int b = 0; b < M5_BTN_COUNT; b++) {
        if (b == trigger_btn) continue;
        m5_btn_state_t *st = &g_button_state[b];
        if (!st->pressed) continue;
        m5_bind_action_t act = st->binding.action;
        if (act == M5_BIND_PASSTHROUGH || act == M5_BIND_KEY) {
            if (st->keycode_emitted != 0) {
                push_key_locked(1, st->key_source ? st->key_source : (M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD),
                                M5_ACTION_UP, st->keycode_emitted, 0);
                st->keycode_emitted = 0;
            }
            if (act == M5_BIND_PASSTHROUGH) {
                int dpad_idx = -1;
                logical_button_keycode((m5_button_id_t)b, &dpad_idx);
                if (dpad_idx >= 0 && g_dpad_dir[dpad_idx]) {
                    g_dpad_dir[dpad_idx] = 0;
                    dpad_cleared = 1;
                }
            }
            st->binding.action = M5_BIND_NONE;
            st->binding.keycode = 0;
        } else if (act == M5_BIND_LAYER_HOLD) {
            /* Keep stored layer-hold binding so its later release decrements the hold count. */
        } else {
            st->binding.action = M5_BIND_NONE;
            st->binding.keycode = 0;
            st->keycode_emitted = 0;
            st->touch_slot = -1;
        }
    }
    if (dpad_cleared) {
        if (stick_mode_locked(M5_STICK_DPAD) != M5_STICK_PASSTHROUGH) {
            update_dpad_stick_rt_locked();
        } else {
            update_hat_axes_locked(1);
        }
    }
    memcpy(g_layer_active, mask, sizeof(mask));
}

/* ---------------- Cursor helpers ---------------- */

static void cursor_emit_log_locked(void) {
    if (!g_profile_loaded || !g_profile.cursor.log_coords) return;
    printf("[M5-CURSOR] x=%.3f y=%.3f\n", g_cursor_nx, g_cursor_ny);
    fflush(stdout);
}

static void cursor_release_press_locked(void) {
    if (g_vslots[M5_CURSOR_SLOT_INDEX].active &&
        g_vslots[M5_CURSOR_SLOT_INDEX].owner == M5_VOWNER_CURSOR) {
        vptr_release_locked(M5_CURSOR_SLOT_INDEX, M5_ACTION_UP);
    }
    g_cursor_pressed = 0;
}

static void cursor_toggle_locked(void) {
    g_cursor_visible = !g_cursor_visible;
    if (!g_cursor_visible) {
        cursor_release_press_locked();
        if (g_cursor_back_down) {
            push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD,
                            M5_ACTION_UP, M5_KEYCODE_BACK, 0);
            g_cursor_back_down = 0;
        }
    }
    if (g_profile_loaded && g_profile.cursor.log_coords) {
        cursor_emit_log_locked();
        g_cursor_log_started = 1;
        g_cursor_last_log_ms = g_last_tick_ms;
    }
}

static void cursor_press_locked(void) {
    if (!g_cursor_visible || g_cursor_pressed) return;
    float w = (float)g_cfg.width;
    float h = (float)g_cfg.height;
    int slot = vptr_press_locked(M5_CURSOR_SLOT_INDEX, M5_VOWNER_CURSOR, 0,
                                 g_cursor_nx * w, g_cursor_ny * h);
    if (slot >= 0) g_cursor_pressed = 1;
}

static void update_dpad_stick_rt_locked(void) {
    g_stick_rt[M5_STICK_DPAD].x = (float)(g_dpad_dir[3] - g_dpad_dir[2]);
    g_stick_rt[M5_STICK_DPAD].y = (float)(g_dpad_dir[1] - g_dpad_dir[0]);
}

/* ---------------- Button binding dispatch ---------------- */

static void engine_apply_binding_press_locked(m5_button_id_t btn, const m5_button_binding_t *b,
                                              int passthrough_keycode, int32_t source,
                                              int dpad_idx) {
    m5_btn_state_t *st = &g_button_state[btn];
    st->binding = *b;
    st->keycode_emitted = 0;
    st->key_source = source;
    st->touch_slot = -1;
    int32_t effective_source = source ? source : (M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD);

    switch (b->action) {
        case M5_BIND_NONE:
        case M5_BIND_PASSTHROUGH: {
            if (dpad_idx >= 0 && stick_mode_locked(M5_STICK_DPAD) != M5_STICK_PASSTHROUGH) {
                g_dpad_dir[dpad_idx] = 1;
                update_dpad_stick_rt_locked();
                break;
            }
            int kc = passthrough_keycode ? passthrough_keycode
                                         : logical_button_keycode(btn, NULL);
            if (kc != 0) {
                push_key_locked(1, effective_source, M5_ACTION_DOWN, kc, 0);
                st->keycode_emitted = kc;
            }
            if (dpad_idx >= 0) {
                g_dpad_dir[dpad_idx] = 1;
                update_hat_axes_locked(1);
            }
            break;
        }
        case M5_BIND_KEY: {
            if (b->keycode != 0) {
                push_key_locked(1, effective_source, M5_ACTION_DOWN, b->keycode, 0);
                st->keycode_emitted = b->keycode;
            }
            break;
        }
        case M5_BIND_TOUCH: {
            float nx = b->norm_x;
            float ny = b->norm_y;
            if (nx < 0.0f) nx = 0.0f;
            if (nx > 1.0f) nx = 1.0f;
            if (ny < 0.0f) ny = 0.0f;
            if (ny > 1.0f) ny = 1.0f;
            int slot = vptr_alloc_non_cursor_locked();
            if (slot >= 0) {
                slot = vptr_press_locked(slot, M5_VOWNER_BUTTON_TOUCH, (int)btn,
                                         nx * (float)g_cfg.width,
                                         ny * (float)g_cfg.height);
            }
            st->touch_slot = slot;
            break;
        }
        case M5_BIND_SWIPE: {
            int old_slot = vptr_find_owner_locked(M5_VOWNER_BUTTON_SWIPE, (int)btn);
            if (old_slot >= 0) vptr_release_locked(old_slot, M5_ACTION_UP);
            memset(&g_swipes[btn], 0, sizeof(g_swipes[btn]));
            float nx = b->norm_x, ny = b->norm_y;
            float nx2 = b->norm_x2, ny2 = b->norm_y2;
            if (nx < 0.0f) nx = 0.0f;
            if (nx > 1.0f) nx = 1.0f;
            if (ny < 0.0f) ny = 0.0f;
            if (ny > 1.0f) ny = 1.0f;
            if (nx2 < 0.0f) nx2 = 0.0f;
            if (nx2 > 1.0f) nx2 = 1.0f;
            if (ny2 < 0.0f) ny2 = 0.0f;
            if (ny2 > 1.0f) ny2 = 1.0f;
            float w = (float)g_cfg.width;
            float h = (float)g_cfg.height;
            int slot = vptr_alloc_non_cursor_locked();
            if (slot >= 0) {
                slot = vptr_press_locked(slot, M5_VOWNER_BUTTON_SWIPE, (int)btn,
                                         nx * w, ny * h);
            }
            if (slot >= 0) {
                m5_swipe_state_t *sw = &g_swipes[btn];
                sw->active = 1;
                sw->button = (int)btn;
                sw->x0 = nx * w;
                sw->y0 = ny * h;
                sw->x1 = nx2 * w;
                sw->y1 = ny2 * h;
                sw->elapsed_ms = 0;
                sw->duration_ms = (b->duration_ms < 1) ? 1u : (uint32_t)b->duration_ms;
            }
            st->touch_slot = slot;
            break;
        }
        case M5_BIND_LAYER_HOLD: {
            int target = b->target_layer;
            if (g_profile_loaded && target >= 1 && target < (int)g_profile.layer_count &&
                target < M5_MAX_LAYERS) {
                g_layer_hold_count[target]++;
                engine_recompute_layers_locked((int)btn);
            }
            break;
        }
        case M5_BIND_LAYER_TOGGLE: {
            int target = b->target_layer;
            if (g_profile_loaded && target >= 1 && target < (int)g_profile.layer_count &&
                target < M5_MAX_LAYERS) {
                g_layer_toggled[target] = !g_layer_toggled[target];
                engine_recompute_layers_locked((int)btn);
            }
            break;
        }
        case M5_BIND_CURSOR:
            cursor_toggle_locked();
            break;
        case M5_BIND_BLOCK:
        default:
            break;
    }
}

static void engine_apply_binding_release_locked(m5_button_id_t btn, int passthrough_keycode,
                                                int32_t source, int dpad_idx) {
    (void)passthrough_keycode;
    (void)source;
    m5_btn_state_t *st = &g_button_state[btn];
    m5_button_binding_t b = st->binding;
    if (b.action == M5_BIND_NONE) {
        st->keycode_emitted = 0;
        st->touch_slot = -1;
        return;
    }
    switch (b.action) {
        case M5_BIND_PASSTHROUGH:
        case M5_BIND_KEY: {
            if (st->keycode_emitted != 0) {
                push_key_locked(1, st->key_source ? st->key_source : (M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD),
                                M5_ACTION_UP, st->keycode_emitted, 0);
            }
            st->keycode_emitted = 0;
            if (b.action == M5_BIND_PASSTHROUGH && dpad_idx >= 0) {
                g_dpad_dir[dpad_idx] = 0;
                if (stick_mode_locked(M5_STICK_DPAD) != M5_STICK_PASSTHROUGH) {
                    update_dpad_stick_rt_locked();
                } else {
                    update_hat_axes_locked(1);
                }
            }
            break;
        }
        case M5_BIND_TOUCH: {
            int slot = vptr_find_owner_locked(M5_VOWNER_BUTTON_TOUCH, (int)btn);
            if (slot >= 0) vptr_release_locked(slot, M5_ACTION_UP);
            break;
        }
        case M5_BIND_SWIPE:
            /* Swipe finishes its timed travel on its own; release does not cancel it. */
            break;
        case M5_BIND_LAYER_HOLD: {
            int target = b.target_layer;
            if (g_profile_loaded && target >= 1 && target < (int)g_profile.layer_count &&
                target < M5_MAX_LAYERS) {
                if (g_layer_hold_count[target] > 0) g_layer_hold_count[target]--;
                engine_recompute_layers_locked((int)btn);
            }
            break;
        }
        case M5_BIND_LAYER_TOGGLE:
        case M5_BIND_CURSOR:
        case M5_BIND_BLOCK:
        default:
            break;
    }
    st->binding.action = M5_BIND_NONE;
    st->binding.keycode = 0;
    st->touch_slot = -1;
}

static void engine_handle_button_locked(m5_button_id_t btn_in, int pressed,
                                        int passthrough_keycode, int32_t source, int dpad_idx) {
    if (btn_in < 0 || btn_in >= M5_BTN_COUNT) return;
    m5_button_id_t btn = canonical_button(btn_in);
    m5_btn_state_t *st = &g_button_state[btn];
    int want = pressed ? 1 : 0;
    if ((st->pressed ? 1 : 0) == want) return;
    st->pressed = want;

    /* Hotkey handling (single button or two-button chord, toggles on press edge). */
    if (g_profile_loaded && g_profile.cursor.enabled) {
        m5_button_id_t h1 = canonical_button(g_profile.cursor.hotkey_btn);
        m5_button_id_t h2 = canonical_button(g_profile.cursor.hotkey_chord_btn);
        int is_h1 = (h1 >= 0 && h1 < M5_BTN_COUNT && btn == h1);
        int is_h2 = (h2 >= 0 && h2 < M5_BTN_COUNT && btn == h2);
        if (h1 >= 0 && h1 < M5_BTN_COUNT && h2 >= 0 && h2 < M5_BTN_COUNT) {
            if (is_h1 || is_h2) {
                int both = (g_button_state[h1].pressed && g_button_state[h2].pressed);
                if (both && !g_cursor_hotkey_armed) {
                    g_cursor_hotkey_armed = 1;
                    cursor_toggle_locked();
                }
                if (!both) g_cursor_hotkey_armed = 0;
                return;
            }
        } else if (is_h1 && h2 < 0) {
            if (want) cursor_toggle_locked();
            return;
        }
    }

    /* Virtual cursor consumes A (click) and B (BACK) while visible. */
    if (g_cursor_visible) {
        if (btn == M5_BTN_A) {
            if (want) cursor_press_locked();
            else cursor_release_press_locked();
            return;
        }
        if (btn == M5_BTN_B) {
            if (want) {
                if (!g_cursor_back_down) {
                    push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD,
                                    M5_ACTION_DOWN, M5_KEYCODE_BACK, 0);
                    g_cursor_back_down = 1;
                }
            } else if (g_cursor_back_down) {
                push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD,
                                M5_ACTION_UP, M5_KEYCODE_BACK, 0);
                g_cursor_back_down = 0;
            }
            return;
        }
    }

    if (want) {
        m5_button_binding_t b;
        engine_resolve_binding_locked(btn, &b);
        engine_apply_binding_press_locked(btn, &b, passthrough_keycode, source, dpad_idx);
    } else {
        engine_apply_binding_release_locked(btn, passthrough_keycode, source, dpad_idx);
    }
}

/* ---------------- Tick-driven updates ---------------- */

static void engine_update_swipes_locked(uint32_t dt_ms) {
    for (int b = 0; b < M5_BTN_COUNT; b++) {
        m5_swipe_state_t *sw = &g_swipes[b];
        if (!sw->active) continue;
        int slot = vptr_find_owner_locked(M5_VOWNER_BUTTON_SWIPE, b);
        if (slot < 0) {
            sw->active = 0;
            continue;
        }
        sw->elapsed_ms += dt_ms;
        float frac;
        if (sw->elapsed_ms >= sw->duration_ms) frac = 1.0f;
        else frac = (float)sw->elapsed_ms / (float)sw->duration_ms;
        float px = sw->x0 + (sw->x1 - sw->x0) * frac;
        float py = sw->y0 + (sw->y1 - sw->y0) * frac;
        vptr_move_locked(slot, px, py);
        if (sw->elapsed_ms >= sw->duration_ms) {
            vptr_release_locked(slot, M5_ACTION_UP);
            sw->active = 0;
        }
    }
}

static void engine_update_sticks_locked(uint32_t dt_ms) {
    if (!g_profile_loaded) return;
    float w = (float)g_cfg.width;
    float h = (float)g_cfg.height;
    float dt_s = (float)dt_ms / 1000.0f;

    /* D-pad vector always mirrors raw d-pad direction state. */
    update_dpad_stick_rt_locked();

    for (int sid = 0; sid < M5_MAX_STICKS; sid++) {
        const m5_stick_profile_t *sp = &g_profile.sticks[sid];
        m5_stick_runtime_t *rt = &g_stick_rt[sid];
        if (sp->mode == M5_STICK_TOUCH_JOYSTICK) {
            float sx = rt->x, sy = rt->y;
            int deflected = fabsf(sx) > M5_STICK_EPS || fabsf(sy) > M5_STICK_EPS;
            if (deflected) {
                float cx = sp->center_x * w;
                float cy = sp->center_y * h;
                float tx = (sp->center_x + sx * sp->radius_x) * w;
                float ty = (sp->center_y + sy * sp->radius_y) * h;
                if (!rt->touch_down) {
                    int slot = vptr_alloc_non_cursor_locked();
                    if (slot >= 0) {
                        slot = vptr_press_locked(slot, M5_VOWNER_STICK, sid, cx, cy);
                    }
                    if (slot >= 0) {
                        rt->touch_down = 1;
                        rt->slot = slot;
                    }
                }
                if (rt->touch_down) vptr_move_locked(rt->slot, tx, ty);
            } else if (rt->touch_down) {
                if (sp->recenter) {
                    vptr_release_locked(rt->slot, M5_ACTION_UP);
                    rt->touch_down = 0;
                    rt->slot = -1;
                }
            }
        } else if (sp->mode == M5_STICK_TOUCH_DRAG) {
            float sx = rt->x, sy = rt->y;
            int deflected = fabsf(sx) > M5_STICK_EPS || fabsf(sy) > M5_STICK_EPS;
            if (deflected) {
                if (!rt->touch_down) {
                    rt->drag_nx = sp->anchor_x;
                    rt->drag_ny = sp->anchor_y;
                    int slot = vptr_alloc_non_cursor_locked();
                    if (slot >= 0) {
                        slot = vptr_press_locked(slot, M5_VOWNER_STICK, sid,
                                                 sp->anchor_x * w, sp->anchor_y * h);
                    }
                    if (slot >= 0) {
                        rt->touch_down = 1;
                        rt->slot = slot;
                    }
                }
                if (rt->touch_down) {
                    rt->drag_nx += sx * sp->sensitivity * dt_s;
                    rt->drag_ny += sy * sp->sensitivity * dt_s;
                    vptr_move_locked(rt->slot, rt->drag_nx * w, rt->drag_ny * h);
                }
            } else if (rt->touch_down) {
                if (sp->recenter) {
                    vptr_release_locked(rt->slot, M5_ACTION_UP);
                    rt->touch_down = 0;
                    rt->slot = -1;
                    rt->drag_nx = sp->anchor_x;
                    rt->drag_ny = sp->anchor_y;
                }
            }
        }
    }
}

static void engine_update_cursor_locked(uint32_t dt_ms, uint32_t now_ms) {
    if (!g_profile_loaded) return;
    if (!g_cursor_visible) {
        if (g_cursor_pressed) cursor_release_press_locked();
        return;
    }
    int sid = (int)g_profile.cursor.stick;
    if (sid < 0 || sid >= M5_MAX_STICKS) sid = M5_STICK_LEFT;
    float sx = g_stick_rt[sid].x;
    float sy = g_stick_rt[sid].y;
    float w = (float)g_cfg.width;
    float h = (float)g_cfg.height;
    float speed = g_profile.cursor.speed_px_per_sec;
    int moved = 0;
    if (dt_ms > 0 && (sx != 0.0f || sy != 0.0f)) {
        float dt_s = (float)dt_ms / 1000.0f;
        float nx = g_cursor_nx + (sx * speed * dt_s) / w;
        float ny = g_cursor_ny + (sy * speed * dt_s) / h;
        if (nx < 0.0f) nx = 0.0f;
        if (nx > 1.0f) nx = 1.0f;
        if (ny < 0.0f) ny = 0.0f;
        if (ny > 1.0f) ny = 1.0f;
        if (nx != g_cursor_nx || ny != g_cursor_ny) {
            g_cursor_nx = nx;
            g_cursor_ny = ny;
            moved = 1;
        }
    }
    if (g_cursor_pressed && g_vslots[M5_CURSOR_SLOT_INDEX].active) {
        vptr_move_locked(M5_CURSOR_SLOT_INDEX, g_cursor_nx * w, g_cursor_ny * h);
    }
    if (g_profile.cursor.log_coords) {
        if (!g_cursor_log_started) {
            cursor_emit_log_locked();
            g_cursor_log_started = 1;
            g_cursor_last_log_ms = now_ms;
        } else if (moved &&
                   (uint32_t)(now_ms - g_cursor_last_log_ms) >= M5_CURSOR_LOG_INTERVAL_MS) {
            cursor_emit_log_locked();
            g_cursor_last_log_ms = now_ms;
        }
    }
}

static void engine_update_sensors_locked(uint32_t now_ms) {
    if (!g_profile_loaded) return;
    const m5_sensor_config_t *sc = &g_profile.sensor;
    float smooth = sc->smoothing;
    if (!(smooth >= 0.0f)) smooth = 0.0f;
    if (smooth > 1.0f) smooth = 1.0f;
    float alpha = 1.0f - smooth;
    int64_t tick_ts = (int64_t)now_ms * 1000000LL;

    if (sc->accel_enabled && !g_sensor_has_accel_override) {
        const m5_stick_profile_t *sp = NULL;
        int sid = -1;
        for (int i = 0; i < M5_MAX_STICKS; i++) {
            if (g_profile.sticks[i].mode == M5_STICK_SENSOR_ACCEL) {
                sp = &g_profile.sticks[i];
                sid = i;
                break;
            }
        }
        float tx = 0.0f, ty = 0.0f, tz = 9.81f;
        if (sp && sid >= 0) {
            float raw_x = g_stick_rt[sid].x;
            float raw_y = g_stick_rt[sid].y;
            float x = sp->invert_x ? -raw_x : raw_x;
            float y = sp->invert_y ? -raw_y : raw_y;
            float max_g = sp->max_tilt_g > 0.0f ? sp->max_tilt_g : M5_DEFAULT_MAX_TILT_G;
            tx = x * max_g * 9.81f;
            ty = y * max_g * 9.81f;
            float rad = 1.0f - (raw_x * raw_x + raw_y * raw_y) * 0.5f;
            if (rad < 0.0f) rad = 0.0f;
            tz = sqrtf(rad) * 9.81f;
        }
        g_sensor_accel_target[0] = tx;
        g_sensor_accel_target[1] = ty;
        g_sensor_accel_target[2] = tz;
        for (int k = 0; k < 3; k++) {
            g_sensor_accel_out[k] += alpha * (g_sensor_accel_target[k] - g_sensor_accel_out[k]);
        }
        g_sensor_accel_ts_ns = tick_ts;
    }

    if (sc->gyro_enabled && !g_sensor_has_gyro_override) {
        const m5_stick_profile_t *sp = NULL;
        int sid = -1;
        for (int i = 0; i < M5_MAX_STICKS; i++) {
            if (g_profile.sticks[i].mode == M5_STICK_SENSOR_GYRO) {
                sp = &g_profile.sticks[i];
                sid = i;
                break;
            }
        }
        float tx = 0.0f, ty = 0.0f, tz = 0.0f;
        if (sp && sid >= 0) {
            float x = g_stick_rt[sid].x;
            float y = g_stick_rt[sid].y;
            if (sp->invert_x) x = -x;
            if (sp->invert_y) y = -y;
            float max_rad = sp->max_rad_s > 0.0f ? sp->max_rad_s : M5_DEFAULT_MAX_RAD_S;
            tx = x * max_rad;
            ty = y * max_rad;
            tz = 0.0f;
        }
        g_sensor_gyro_target[0] = tx;
        g_sensor_gyro_target[1] = ty;
        g_sensor_gyro_target[2] = tz;
        for (int k = 0; k < 3; k++) {
            g_sensor_gyro_out[k] += alpha * (g_sensor_gyro_target[k] - g_sensor_gyro_out[k]);
        }
        g_sensor_gyro_ts_ns = tick_ts;
    }
}

static void engine_on_focus_lost_locked(void) {
    for (int slot = 0; slot < M5_VIRT_POINTER_SLOTS; slot++) {
        g_vslots[slot].active = 0;
        g_vslots[slot].owner = M5_VOWNER_NONE;
        g_vslots[slot].owner_id = 0;
    }
    memset(g_swipes, 0, sizeof(g_swipes));
    for (int si = 0; si < M5_MAX_STICKS; si++) {
        g_stick_rt[si].touch_down = 0;
        g_stick_rt[si].slot = -1;
    }
    g_cursor_pressed = 0;
    if (g_cursor_back_down) {
        push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD,
                        M5_ACTION_UP, M5_KEYCODE_BACK, 0);
        g_cursor_back_down = 0;
    }
    for (int b = 0; b < M5_BTN_COUNT; b++) {
        m5_btn_state_t *st = &g_button_state[b];
        if (st->pressed &&
            (st->binding.action == M5_BIND_KEY ||
             st->binding.action == M5_BIND_PASSTHROUGH) && st->keycode_emitted != 0) {
            push_key_locked(1, st->key_source ? st->key_source : (M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD),
                            M5_ACTION_UP, st->keycode_emitted, 0);
        }
        st->pressed = 0;
        st->binding.action = M5_BIND_NONE;
        st->binding.keycode = 0;
        st->keycode_emitted = 0;
        st->touch_slot = -1;
    }
    /* Drop transient layer state so focus loss cannot leave a held layer wedged. */
    memset(g_layer_hold_count, 0, sizeof(g_layer_hold_count));
    memset(g_layer_toggled, 0, sizeof(g_layer_toggled));
    memset(g_layer_active, 0, sizeof(g_layer_active));
    if (g_profile_loaded && g_profile.layer_count > 0) g_layer_active[0] = 1;
}

/* ---------------- Public name parsers ---------------- */

static int parse_button_name_token(const char *name, m5_button_id_t *out) {
    if (!name || !out) return -1;
    const char *p = name;
    while (*p && isspace((unsigned char)*p)) p++;
    const char *end = p + strlen(p);
    while (end > p && isspace((unsigned char)end[-1])) end--;
    size_t len = (size_t)(end - p);
    if (len == 0 || len >= 32) return -1;
    char buf[32];
    for (size_t i = 0; i < len; i++) {
        buf[i] = (char)tolower((unsigned char)p[i]);
    }
    buf[len] = '\0';
    static const struct {
        const char *name;
        m5_button_id_t id;
    } kNames[] = {
        {"a", M5_BTN_A},
        {"b", M5_BTN_B},
        {"x", M5_BTN_X},
        {"y", M5_BTN_Y},
        {"l1", M5_BTN_L1},
        {"r1", M5_BTN_R1},
        {"l2", M5_BTN_L2},
        {"r2", M5_BTN_R2},
        {"l3", M5_BTN_L3},
        {"r3", M5_BTN_R3},
        {"start", M5_BTN_START},
        {"select", M5_BTN_SELECT},
        {"guide", M5_BTN_GUIDE},
        {"up", M5_BTN_UP},
        {"down", M5_BTN_DOWN},
        {"left", M5_BTN_LEFT},
        {"right", M5_BTN_RIGHT},
        {"back", M5_BTN_BACK},
        {"dpad_up", M5_BTN_UP},
        {"dpad_down", M5_BTN_DOWN},
        {"dpad_left", M5_BTN_LEFT},
        {"dpad_right", M5_BTN_RIGHT},
    };
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++) {
        if (strcmp(buf, kNames[i].name) == 0) {
            *out = kNames[i].id;
            return 0;
        }
    }
    return -1;
}

m5_button_id_t m5_button_from_name(const char *name) {
    m5_button_id_t id = M5_BTN_NONE;
    if (parse_button_name_token(name, &id) != 0) return M5_BTN_NONE;
    return id;
}

int m5_hotkey_parse(const char *spec, m5_button_id_t *out_btn, m5_button_id_t *out_chord_btn) {
    if (out_btn) *out_btn = M5_BTN_NONE;
    if (out_chord_btn) *out_chord_btn = M5_BTN_NONE;
    if (!spec) return -1;
    size_t slen = strlen(spec);
    if (slen == 0 || slen >= 96) return -1;
    char buf[96];
    memcpy(buf, spec, slen + 1);
    /* Reject more than one '+'. */
    char *first_plus = strchr(buf, '+');
    if (first_plus && strchr(first_plus + 1, '+')) return -1;
    if (first_plus) {
        *first_plus = '\0';
        m5_button_id_t a = m5_button_from_name(buf);
        m5_button_id_t b = m5_button_from_name(first_plus + 1);
        if (a == M5_BTN_NONE || b == M5_BTN_NONE) return -1;
        if (a == b) return -1;
        if (out_btn) *out_btn = a;
        if (out_chord_btn) *out_chord_btn = b;
        return 0;
    }
    m5_button_id_t a = m5_button_from_name(buf);
    if (a == M5_BTN_NONE) return -1;
    if (out_btn) *out_btn = a;
    return 0;
}

static void handle_controller_button(const SDL_ControllerButtonEvent *e, int *out_quit) {
    int pressed = (e->state == SDL_PRESSED) ? 1 : 0;
    int action = pressed ? M5_ACTION_DOWN : M5_ACTION_UP;
    int dpad_idx = -1;
    int kc = map_sdl_controller_button(e->button, &dpad_idx);
    m5_button_id_t logical = map_sdl_controller_button_id(e->button);

    pthread_mutex_lock(&g_in_mtx);
    if (e->button == SDL_CONTROLLER_BUTTON_START) g_btn_start_held = pressed;
    if (e->button == SDL_CONTROLLER_BUTTON_BACK)  g_btn_select_held = pressed;
    if (g_btn_start_held && g_btn_select_held) {
        g_stats.quit_requested = 1;
        if (out_quit) *out_quit = 1;
    }

    if (logical != M5_BTN_NONE) {
        engine_handle_button_locked(logical, pressed, kc,
                                    M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, dpad_idx);
    } else if (kc != 0) {
        push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, action, kc, 0);
    }
    pthread_mutex_unlock(&g_in_mtx);
}

static void handle_controller_axis(const SDL_ControllerAxisEvent *e) {
    float raw = (e->value < 0)
                    ? ((float)e->value / 32768.0f)
                    : ((float)e->value / 32767.0f);
    if (raw < -1.0f) raw = -1.0f;
    if (raw > 1.0f) raw = 1.0f;

    pthread_mutex_lock(&g_in_mtx);
    float dz = g_cfg.stick_deadzone;
    switch (e->axis) {
        case SDL_CONTROLLER_AXIS_LEFTX: {
            float v = apply_deadzone(raw, dz);
            g_stick_rt[M5_STICK_LEFT].x = v;
            if (stick_mode_locked(M5_STICK_LEFT) != M5_STICK_PASSTHROUGH) break;
            if ((v == 0.0f && g_axes[M5_AXIS_X] != 0.0f) || fabsf(v - g_axes[M5_AXIS_X]) > 1e-3f) {
                g_axes[M5_AXIS_X] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_LEFTY: {
            float v = apply_deadzone(raw, dz);
            g_stick_rt[M5_STICK_LEFT].y = v;
            if (stick_mode_locked(M5_STICK_LEFT) != M5_STICK_PASSTHROUGH) break;
            if ((v == 0.0f && g_axes[M5_AXIS_Y] != 0.0f) || fabsf(v - g_axes[M5_AXIS_Y]) > 1e-3f) {
                g_axes[M5_AXIS_Y] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_RIGHTX: {
            float v = apply_deadzone(raw, dz);
            g_stick_rt[M5_STICK_RIGHT].x = v;
            if (stick_mode_locked(M5_STICK_RIGHT) != M5_STICK_PASSTHROUGH) break;
            int axis = (g_cfg.right_stick_mode == M5_RSTICK_RX_RY) ? M5_AXIS_RX : M5_AXIS_Z;
            if ((v == 0.0f && g_axes[axis] != 0.0f) || fabsf(v - g_axes[axis]) > 1e-3f) {
                g_axes[axis] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_RIGHTY: {
            float v = apply_deadzone(raw, dz);
            g_stick_rt[M5_STICK_RIGHT].y = v;
            if (stick_mode_locked(M5_STICK_RIGHT) != M5_STICK_PASSTHROUGH) break;
            int axis = (g_cfg.right_stick_mode == M5_RSTICK_RX_RY) ? M5_AXIS_RY : M5_AXIS_RZ;
            if ((v == 0.0f && g_axes[axis] != 0.0f) || fabsf(v - g_axes[axis]) > 1e-3f) {
                g_axes[axis] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: {
            float trig = raw < 0.0f ? 0.0f : raw;
            if (trig < 0.05f) trig = 0.0f;
            if (fabsf(trig - g_axes[M5_AXIS_LTRIGGER]) > 1e-5f ||
                fabsf(trig - g_axes[M5_AXIS_BRAKE]) > 1e-5f) {
                g_axes[M5_AXIS_LTRIGGER] = trig;
                g_axes[M5_AXIS_BRAKE] = trig;
                push_joy_motion_locked(1);
            }
            if (!g_l2_digital && trig >= 0.5f) {
                g_l2_digital = 1;
                engine_handle_button_locked(M5_BTN_L2, 1, M5_KEYCODE_BUTTON_L2,
                                            M5_SOURCE_GAMEPAD, -1);
            } else if (g_l2_digital && trig < 0.3f) {
                g_l2_digital = 0;
                engine_handle_button_locked(M5_BTN_L2, 0, M5_KEYCODE_BUTTON_L2,
                                            M5_SOURCE_GAMEPAD, -1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: {
            float trig = raw < 0.0f ? 0.0f : raw;
            if (trig < 0.05f) trig = 0.0f;
            if (fabsf(trig - g_axes[M5_AXIS_RTRIGGER]) > 1e-5f ||
                fabsf(trig - g_axes[M5_AXIS_GAS]) > 1e-5f) {
                g_axes[M5_AXIS_RTRIGGER] = trig;
                g_axes[M5_AXIS_GAS] = trig;
                push_joy_motion_locked(1);
            }
            if (!g_r2_digital && trig >= 0.5f) {
                g_r2_digital = 1;
                engine_handle_button_locked(M5_BTN_R2, 1, M5_KEYCODE_BUTTON_R2,
                                            M5_SOURCE_GAMEPAD, -1);
            } else if (g_r2_digital && trig < 0.3f) {
                g_r2_digital = 0;
                engine_handle_button_locked(M5_BTN_R2, 0, M5_KEYCODE_BUTTON_R2,
                                            M5_SOURCE_GAMEPAD, -1);
            }
            break;
        }
        default:
            break;
    }
    pthread_mutex_unlock(&g_in_mtx);
}

static void handle_keyboard_event(const SDL_KeyboardEvent *e, int *out_quit) {
    if (e->repeat) return;
    int pressed = (e->state == SDL_PRESSED) ? 1 : 0;
    int action = pressed ? M5_ACTION_DOWN : M5_ACTION_UP;
    SDL_Keycode sym = e->keysym.sym;

    /* Ctrl+Q / Shift+Escape provides a clean desktop exit hotkey */
    if (pressed && ((sym == SDLK_ESCAPE && (e->keysym.mod & KMOD_SHIFT)) ||
                    (sym == SDLK_q && (e->keysym.mod & KMOD_CTRL)))) {
        pthread_mutex_lock(&g_in_mtx);
        g_stats.quit_requested = 1;
        pthread_mutex_unlock(&g_in_mtx);
        if (out_quit) *out_quit = 1;
        return;
    }

    int wasd_idx = -1;
    int kc = 0;
    switch (sym) {
        case SDLK_w:          wasd_idx = 0; break;
        case SDLK_s:          wasd_idx = 1; break;
        case SDLK_a:          wasd_idx = 2; break;
        case SDLK_d:          wasd_idx = 3; break;
        case SDLK_UP:         kc = M5_KEYCODE_DPAD_UP; break;
        case SDLK_DOWN:       kc = M5_KEYCODE_DPAD_DOWN; break;
        case SDLK_LEFT:       kc = M5_KEYCODE_DPAD_LEFT; break;
        case SDLK_RIGHT:      kc = M5_KEYCODE_DPAD_RIGHT; break;
        case SDLK_RETURN:
        case SDLK_SPACE:      kc = M5_KEYCODE_BUTTON_A; break;
        case SDLK_c:          kc = M5_KEYCODE_BUTTON_B; break;
        case SDLK_f:          kc = M5_KEYCODE_BUTTON_X; break;
        case SDLK_r:          kc = M5_KEYCODE_BUTTON_Y; break;
        case SDLK_q:          kc = M5_KEYCODE_BUTTON_L1; break;
        case SDLK_e:          kc = M5_KEYCODE_BUTTON_R1; break;
        case SDLK_p:          kc = M5_KEYCODE_BUTTON_START; break;
        case SDLK_ESCAPE:     kc = M5_KEYCODE_BACK; break;
        default: break;
    }

    pthread_mutex_lock(&g_in_mtx);
    if (wasd_idx >= 0) {
        g_kb_wasd[wasd_idx] = pressed;
        float nx = (float)(g_kb_wasd[3] - g_kb_wasd[2]);
        float ny = (float)(g_kb_wasd[1] - g_kb_wasd[0]);
        g_stick_rt[M5_STICK_LEFT].x = nx;
        g_stick_rt[M5_STICK_LEFT].y = ny;
        if (stick_mode_locked(M5_STICK_LEFT) == M5_STICK_PASSTHROUGH) {
            g_axes[M5_AXIS_X] = nx;
            g_axes[M5_AXIS_Y] = ny;
            push_joy_motion_locked(1);
        }
    } else if (kc != 0) {
        push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, action, kc, 0);
    }
    pthread_mutex_unlock(&g_in_mtx);
}

static void scale_window_xy(int wx, int wy, Uint32 window_id, int cfg_w, int cfg_h,
                            float *out_x, float *out_y) {
    int win_w = cfg_w > 0 ? cfg_w : TALOS_DEFAULT_WIDTH;
    int win_h = cfg_h > 0 ? cfg_h : TALOS_DEFAULT_HEIGHT;
    if (window_id != 0) {
        SDL_Window *w = SDL_GetWindowFromID(window_id);
        if (w) {
            int gw = 0, gh = 0;
            SDL_GetWindowSize(w, &gw, &gh);
            if (gw > 0 && gh > 0) {
                win_w = gw;
                win_h = gh;
            }
        }
    }
    float tw = (float)(cfg_w > 0 ? cfg_w : TALOS_DEFAULT_WIDTH);
    float th = (float)(cfg_h > 0 ? cfg_h : TALOS_DEFAULT_HEIGHT);
    float sx = ((float)wx / (float)win_w) * tw;
    float sy = ((float)wy / (float)win_h) * th;
    if (sx < 0.0f) sx = 0.0f;
    if (sx > tw) sx = tw;
    if (sy < 0.0f) sy = 0.0f;
    if (sy > th) sy = th;
    *out_x = sx;
    *out_y = sy;
}

/* --------------------------------------------------------------------------
 * Public M5 Input API
 * -------------------------------------------------------------------------- */
int m5_input_init(const m5_input_config_t *cfg) {
    pthread_mutex_lock(&g_in_mtx);
    int was_init = g_initialized;
    pthread_mutex_unlock(&g_in_mtx);
    if (was_init) {
        m5_input_shutdown();
    }

    const char *db_path = (cfg && cfg->controller_db_path) ? cfg->controller_db_path : NULL;
    pthread_mutex_lock(&g_in_mtx);
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_cfg.width = (cfg && cfg->width > 0) ? cfg->width : TALOS_DEFAULT_WIDTH;
    g_cfg.height = (cfg && cfg->height > 0) ? cfg->height : TALOS_DEFAULT_HEIGHT;
    g_cfg.stick_deadzone = (cfg && cfg->stick_deadzone >= 0.0f && cfg->stick_deadzone <= 0.5f)
                               ? cfg->stick_deadzone
                               : 0.08f;
    g_cfg.controller_db_path = NULL;
    g_cfg.enable_sdl = cfg ? cfg->enable_sdl : 1;
    g_cfg.virtual_gamepad = cfg ? cfg->virtual_gamepad : 1;
    snprintf(g_gamepad_name, sizeof(g_gamepad_name), "%s",
             (cfg && cfg->gamepad_name && cfg->gamepad_name[0]) ? cfg->gamepad_name : "Generic Gamepad");
    g_cfg.gamepad_name = g_gamepad_name;
    g_cfg.right_stick_mode = cfg ? cfg->right_stick_mode : M5_RSTICK_Z_RZ;
    int enable_sdl = g_cfg.enable_sdl;

    memset(g_controllers, 0, sizeof(g_controllers));
    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) g_ctrl_ids[i] = -1;
    g_ctrl_count = 0;
    memset(g_axes, 0, sizeof(g_axes));
    memset(g_dpad_dir, 0, sizeof(g_dpad_dir));
    memset(g_kb_wasd, 0, sizeof(g_kb_wasd));
    g_btn_start_held = 0;
    g_btn_select_held = 0;
    g_l2_digital = 0;
    g_r2_digital = 0;
    g_mouse_down = 0;
    memset(g_touches, 0, sizeof(g_touches));
    g_touch_count = 0;
    g_q_head = g_q_tail = g_q_count = 0;
    g_focus_pending = 0;
    g_focus_value = 1;
    memset(&g_stats, 0, sizeof(g_stats));
    engine_reset_state_locked(cfg ? cfg->control_profile : NULL);
    g_q_head = g_q_tail = g_q_count = 0;
    pthread_mutex_unlock(&g_in_mtx);

    if (enable_sdl) {
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
            fprintf(stderr, "[M5] SDL_InitSubSystem(GAMECONTROLLER) failed: %s\n", SDL_GetError());
            return -1;
        }
        pthread_mutex_lock(&g_in_mtx);
        g_sdl_owned = 1;
        pthread_mutex_unlock(&g_in_mtx);
        SDL_GameControllerEventState(SDL_ENABLE);

        if (db_path && access(db_path, R_OK) == 0) {
            int added = SDL_GameControllerAddMappingsFromFile(db_path);
            if (added < 0) {
                fprintf(stderr, "[M5] Warning: failed loading SDL controller DB %s: %s\n",
                        db_path, SDL_GetError());
            } else {
                printf("[M5] Loaded %d SDL controller mapping(s) from %s\n",
                       added, db_path);
            }
        }

        int n_joy = SDL_NumJoysticks();
        for (int i = 0; i < n_joy; i++) {
            open_controller_index(i);
        }
    }

    pthread_mutex_lock(&g_in_mtx);
    g_initialized = 1;
    pthread_mutex_unlock(&g_in_mtx);
    return 0;
}

void m5_input_shutdown(void) {
    SDL_GameController *to_close[M5_MAX_CONTROLLERS];
    int sdl_owned = 0;
    pthread_mutex_lock(&g_in_mtx);
    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) {
        to_close[i] = g_controllers[i];
        g_controllers[i] = NULL;
        g_ctrl_ids[i] = -1;
    }
    g_ctrl_count = 0;
    engine_reset_state_locked(NULL);
    memset(g_touches, 0, sizeof(g_touches));
    g_touch_count = 0;
    g_q_head = g_q_tail = g_q_count = 0;
    sdl_owned = g_sdl_owned;
    g_sdl_owned = 0;
    g_initialized = 0;
    pthread_mutex_unlock(&g_in_mtx);

    for (int i = 0; i < M5_MAX_CONTROLLERS; i++) {
        if (to_close[i]) SDL_GameControllerClose(to_close[i]);
    }
    if (sdl_owned) {
        SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK);
    }
}

int m5_input_is_initialized(void) {
    pthread_mutex_lock(&g_in_mtx);
    int v = g_initialized;
    pthread_mutex_unlock(&g_in_mtx);
    return v;
}

void m5_input_poll_sdl_events(int *out_quit_requested) {
    if (out_quit_requested) *out_quit_requested = 0;
    pthread_mutex_lock(&g_in_mtx);
    int active = (g_initialized && g_sdl_owned);
    pthread_mutex_unlock(&g_in_mtx);
    if (!active) return;

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        pthread_mutex_lock(&g_in_mtx);
        g_stats.sdl_events_polled++;
        pthread_mutex_unlock(&g_in_mtx);

        switch (ev.type) {
            case SDL_QUIT:
                pthread_mutex_lock(&g_in_mtx);
                g_stats.quit_requested = 1;
                pthread_mutex_unlock(&g_in_mtx);
                if (out_quit_requested) *out_quit_requested = 1;
                break;

            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED ||
                    ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    pthread_mutex_lock(&g_in_mtx);
                    g_focus_value = (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) ? 1 : 0;
                    g_focus_pending = 1;
                    if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                        /* Release active touches so focus loss cannot wedge pointer slots. */
                        if (g_touch_count > 0) {
                            emit_touch_locked(M5_ACTION_CANCEL);
                            g_touch_count = 0;
                        }
                        g_mouse_down = 0;
                        engine_on_focus_lost_locked();
                    }
                    pthread_mutex_unlock(&g_in_mtx);
                }
                break;

            case SDL_CONTROLLERDEVICEADDED:
                open_controller_index(ev.cdevice.which);
                break;

            case SDL_CONTROLLERDEVICEREMOVED:
                close_controller_id(ev.cdevice.which);
                break;

            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP:
                handle_controller_button(&ev.cbutton, out_quit_requested);
                break;

            case SDL_CONTROLLERAXISMOTION:
                handle_controller_axis(&ev.caxis);
                break;

            case SDL_KEYDOWN:
            case SDL_KEYUP:
                handle_keyboard_event(&ev.key, out_quit_requested);
                break;

            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP: {
                if (ev.button.which != SDL_TOUCH_MOUSEID && ev.button.button == SDL_BUTTON_LEFT) {
                    pthread_mutex_lock(&g_in_mtx);
                    int cfg_w = g_cfg.width;
                    int cfg_h = g_cfg.height;
                    pthread_mutex_unlock(&g_in_mtx);
                    float sx = 0.0f, sy = 0.0f;
                    scale_window_xy(ev.button.x, ev.button.y, ev.button.windowID, cfg_w, cfg_h, &sx, &sy);
                    int act = (ev.type == SDL_MOUSEBUTTONDOWN) ? M5_ACTION_DOWN : M5_ACTION_UP;
                    pthread_mutex_lock(&g_in_mtx);
                    g_mouse_down = (ev.type == SDL_MOUSEBUTTONDOWN) ? 1 : 0;
                    push_touch_locked(act, M5_PHYS_POINTER_ID_BASE, sx, sy);
                    pthread_mutex_unlock(&g_in_mtx);
                }
                break;
            }

            case SDL_MOUSEMOTION: {
                if (ev.motion.which != SDL_TOUCH_MOUSEID) {
                    pthread_mutex_lock(&g_in_mtx);
                    int is_down = g_mouse_down;
                    int cfg_w = g_cfg.width;
                    int cfg_h = g_cfg.height;
                    pthread_mutex_unlock(&g_in_mtx);
                    if (is_down) {
                        float sx = 0.0f, sy = 0.0f;
                        scale_window_xy(ev.motion.x, ev.motion.y, ev.motion.windowID, cfg_w, cfg_h, &sx, &sy);
                        pthread_mutex_lock(&g_in_mtx);
                        push_touch_locked(M5_ACTION_MOVE, M5_PHYS_POINTER_ID_BASE, sx, sy);
                        pthread_mutex_unlock(&g_in_mtx);
                    }
                }
                break;
            }

            case SDL_FINGERDOWN:
            case SDL_FINGERUP:
            case SDL_FINGERMOTION: {
                int act = M5_ACTION_MOVE;
                if (ev.type == SDL_FINGERDOWN) act = M5_ACTION_DOWN;
                else if (ev.type == SDL_FINGERUP) act = M5_ACTION_UP;
                pthread_mutex_lock(&g_in_mtx);
                float tw = (float)(g_cfg.width > 0 ? g_cfg.width : TALOS_DEFAULT_WIDTH);
                float th = (float)(g_cfg.height > 0 ? g_cfg.height : TALOS_DEFAULT_HEIGHT);
                push_touch_locked(act, map_sdl_finger_id(ev.tfinger.fingerId),
                                  ev.tfinger.x * tw, ev.tfinger.y * th);
                pthread_mutex_unlock(&g_in_mtx);
                break;
            }

            default:
                break;
        }
    }

    /* Advance profile timers (swipes, sticks, cursor) once per poll. */
    m5_input_tick((uint32_t)SDL_GetTicks());
}

int m5_input_pop_event(m2_input_event_t *out_ev) {
    if (!out_ev) return 0;
    pthread_mutex_lock(&g_in_mtx);
    if (g_q_count == 0) {
        pthread_mutex_unlock(&g_in_mtx);
        return 0;
    }
    *out_ev = g_queue[g_q_head];
    g_q_head = (g_q_head + 1u) % M5_EVENT_QUEUE_CAP;
    g_q_count--;
    pthread_mutex_unlock(&g_in_mtx);
    return 1;
}

int m5_input_pop_focus_event(int *out_has_focus) {
    if (!out_has_focus) return 0;
    pthread_mutex_lock(&g_in_mtx);
    if (!g_focus_pending) {
        pthread_mutex_unlock(&g_in_mtx);
        return 0;
    }
    *out_has_focus = g_focus_value;
    g_focus_pending = 0;
    pthread_mutex_unlock(&g_in_mtx);
    return 1;
}

int m5_input_is_gamepad_present(void) {
    pthread_mutex_lock(&g_in_mtx);
    int present = (g_initialized && (g_cfg.virtual_gamepad || g_ctrl_count > 0)) ? 1 : 0;
    pthread_mutex_unlock(&g_in_mtx);
    return present;
}

const char *m5_input_get_gamepad_name(int device_id) {
    (void)device_id;
    return g_gamepad_name;
}

void m5_input_notify_injected(void) {
    pthread_mutex_lock(&g_in_mtx);
    g_stats.events_injected++;
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_push_key(int device_id, int source, int action, int keycode, int meta) {
    pthread_mutex_lock(&g_in_mtx);
    push_key_locked(device_id, source, action, keycode, meta);
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_push_joy_axis(int device_id, int axis, float value) {
    if (axis < 0 || axis >= M2_INPUT_MAX_AXES) return;
    pthread_mutex_lock(&g_in_mtx);
    int sid = -1;
    int coord = 0;
    if (axis == M5_AXIS_X) {
        sid = M5_STICK_LEFT;
        coord = 0;
    } else if (axis == M5_AXIS_Y) {
        sid = M5_STICK_LEFT;
        coord = 1;
    } else if (g_cfg.right_stick_mode == M5_RSTICK_RX_RY) {
        if (axis == M5_AXIS_RX) {
            sid = M5_STICK_RIGHT;
            coord = 0;
        } else if (axis == M5_AXIS_RY) {
            sid = M5_STICK_RIGHT;
            coord = 1;
        }
    } else {
        if (axis == M5_AXIS_Z) {
            sid = M5_STICK_RIGHT;
            coord = 0;
        } else if (axis == M5_AXIS_RZ) {
            sid = M5_STICK_RIGHT;
            coord = 1;
        }
    }
    if (sid >= 0) {
        if (coord == 0) g_stick_rt[sid].x = value;
        else g_stick_rt[sid].y = value;
    }
    int passthrough = (sid < 0) || (stick_mode_locked(sid) == M5_STICK_PASSTHROUGH);
    if (passthrough) {
        g_axes[axis] = value;
        push_joy_motion_locked(device_id);
    }
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_push_touch(int action, int pointer_id, float x, float y) {
    pthread_mutex_lock(&g_in_mtx);
    push_touch_locked(action, pointer_id, x, y);
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_push_button(m5_button_id_t btn, int pressed) {
    if (btn < 0 || btn >= M5_BTN_COUNT) return;
    int dpad_idx = -1;
    int kc = logical_button_keycode(btn, &dpad_idx);
    pthread_mutex_lock(&g_in_mtx);
    engine_handle_button_locked(btn, pressed ? 1 : 0, kc,
                                M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, dpad_idx);
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_push_sensor(int sensor_type, float x, float y, float z, int64_t timestamp_ns) {
    pthread_mutex_lock(&g_in_mtx);
    switch (sensor_type) {
        case M2_SENSOR_ACCELEROMETER:
            g_sensor_override_accel[0] = x;
            g_sensor_override_accel[1] = y;
            g_sensor_override_accel[2] = z;
            g_sensor_accel_target[0] = x;
            g_sensor_accel_target[1] = y;
            g_sensor_accel_target[2] = z;
            g_sensor_accel_out[0] = x;
            g_sensor_accel_out[1] = y;
            g_sensor_accel_out[2] = z;
            g_sensor_has_accel_override = 1;
            g_sensor_accel_ts_ns = timestamp_ns;
            break;
        case M2_SENSOR_GYROSCOPE:
            g_sensor_override_gyro[0] = x;
            g_sensor_override_gyro[1] = y;
            g_sensor_override_gyro[2] = z;
            g_sensor_gyro_target[0] = x;
            g_sensor_gyro_target[1] = y;
            g_sensor_gyro_target[2] = z;
            g_sensor_gyro_out[0] = x;
            g_sensor_gyro_out[1] = y;
            g_sensor_gyro_out[2] = z;
            g_sensor_has_gyro_override = 1;
            g_sensor_gyro_ts_ns = timestamp_ns;
            break;
        case M2_SENSOR_GRAVITY:
            g_sensor_override_gravity[0] = x;
            g_sensor_override_gravity[1] = y;
            g_sensor_override_gravity[2] = z;
            g_sensor_has_gravity_override = 1;
            g_sensor_gravity_ts_ns = timestamp_ns;
            break;
        default:
            break;
    }
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_set_control_profile(const m5_control_profile_t *profile) {
    pthread_mutex_lock(&g_in_mtx);
    engine_reset_state_locked(profile);
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_tick(uint32_t now_ms) {
    pthread_mutex_lock(&g_in_mtx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_in_mtx);
        return;
    }
    uint32_t dt_ms = 0;
    if (now_ms >= g_last_tick_ms) {
        dt_ms = now_ms - g_last_tick_ms;
        if (dt_ms > 100u) dt_ms = 100u;
    }
    g_last_tick_ms = now_ms;
    if (g_profile_loaded) {
        engine_update_sensors_locked(now_ms);
        engine_update_sticks_locked(dt_ms);
        engine_update_swipes_locked(dt_ms);
        engine_update_cursor_locked(dt_ms, now_ms);
    }
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_get_cursor_state(int *out_visible, float *out_norm_x, float *out_norm_y,
                               int *out_pressed) {
    pthread_mutex_lock(&g_in_mtx);
    if (out_visible) *out_visible = g_cursor_visible;
    if (out_norm_x) *out_norm_x = g_cursor_nx;
    if (out_norm_y) *out_norm_y = g_cursor_ny;
    if (out_pressed) *out_pressed = g_cursor_pressed;
    pthread_mutex_unlock(&g_in_mtx);
}

int m5_input_get_sensor_sample(int sensor_type, float out_xyz[3], int64_t *out_timestamp_ns) {
    pthread_mutex_lock(&g_in_mtx);
    int ok = 0;
    float vals[3] = {0.0f, 0.0f, 0.0f};
    int64_t ts = 0;
    int accel_avail = g_profile_loaded && g_profile.sensor.accel_enabled;
    int gyro_avail = g_profile_loaded && g_profile.sensor.gyro_enabled;
    switch (sensor_type) {
        case M2_SENSOR_ACCELEROMETER:
            if (g_sensor_has_accel_override || accel_avail) {
                memcpy(vals, g_sensor_accel_out, sizeof(vals));
                ts = g_sensor_accel_ts_ns;
                ok = 1;
            }
            break;
        case M2_SENSOR_GYROSCOPE:
            if (g_sensor_has_gyro_override || gyro_avail) {
                memcpy(vals, g_sensor_gyro_out, sizeof(vals));
                ts = g_sensor_gyro_ts_ns;
                ok = 1;
            }
            break;
        case M2_SENSOR_GRAVITY:
            if (g_sensor_has_gravity_override) {
                memcpy(vals, g_sensor_override_gravity, sizeof(vals));
                ts = g_sensor_gravity_ts_ns;
                ok = 1;
            } else if (g_sensor_has_accel_override || accel_avail) {
                memcpy(vals, g_sensor_accel_out, sizeof(vals));
                ts = g_sensor_accel_ts_ns;
                ok = 1;
            }
            break;
        default:
            break;
    }
    if (ok) {
        if (out_xyz) memcpy(out_xyz, vals, sizeof(vals));
        if (out_timestamp_ns) *out_timestamp_ns = ts;
    }
    pthread_mutex_unlock(&g_in_mtx);
    return ok;
}

int m5_input_get_controller_count(void) {
    pthread_mutex_lock(&g_in_mtx);
    int n = g_ctrl_count;
    pthread_mutex_unlock(&g_in_mtx);
    return n;
}

void m5_input_get_stats(m5_input_stats_t *out_stats) {
    if (!out_stats) return;
    pthread_mutex_lock(&g_in_mtx);
    *out_stats = g_stats;
    pthread_mutex_unlock(&g_in_mtx);
}
