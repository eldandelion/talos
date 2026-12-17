#include "loader/m5_input.h"
#include "loader/talos_defaults.h"

#include <SDL.h>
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
static void push_touch_locked(int32_t action, int32_t pointer_id, float x, float y) {
    int masked = action & M5_ACTION_MASK;
    int idx = find_touch_locked(pointer_id);

    if (masked == M5_ACTION_DOWN || masked == M5_ACTION_POINTER_DOWN) {
        if (idx >= 0) {
            /* Same pointer id pressed again: refresh position only. */
            g_touches[idx].x = x;
            g_touches[idx].y = y;
            emit_touch_locked(g_touch_count == 1 ? M5_ACTION_DOWN : M5_ACTION_MOVE);
            return;
        }
        if (g_touch_count >= M2_INPUT_MAX_POINTERS) return; /* drop 9th+ pointer */
        int slot = g_touch_count++;
        g_touches[slot].id = pointer_id;
        g_touches[slot].x = x;
        g_touches[slot].y = y;
        int32_t packed = (slot == 0)
                             ? M5_ACTION_DOWN
                             : (M5_ACTION_POINTER_DOWN |
                                ((int32_t)slot << M5_ACTION_POINTER_INDEX_SHIFT));
        emit_touch_locked(packed);
        return;
    }

    if (masked == M5_ACTION_MOVE) {
        if (idx < 0) return;
        g_touches[idx].x = x;
        g_touches[idx].y = y;
        emit_touch_locked(M5_ACTION_MOVE);
        return;
    }

    if (masked == M5_ACTION_UP || masked == M5_ACTION_POINTER_UP) {
        if (idx < 0) return;
        g_touches[idx].x = x;
        g_touches[idx].y = y;
        if (g_touch_count == 1) {
            emit_touch_locked(M5_ACTION_UP);
            g_touch_count = 0;
            return;
        }
        int32_t packed = M5_ACTION_POINTER_UP |
                         ((int32_t)idx << M5_ACTION_POINTER_INDEX_SHIFT);
        emit_touch_locked(packed); /* lifted pointer still reported at idx */
        for (int i = idx; i < g_touch_count - 1; i++) {
            g_touches[i] = g_touches[i + 1];
        }
        g_touch_count--;
        return;
    }

    if (masked == M5_ACTION_CANCEL) {
        if (g_touch_count <= 0) return;
        emit_touch_locked(M5_ACTION_CANCEL);
        g_touch_count = 0;
        return;
    }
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

static void handle_controller_button(const SDL_ControllerButtonEvent *e, int *out_quit) {
    int pressed = (e->state == SDL_PRESSED) ? 1 : 0;
    int action = pressed ? M5_ACTION_DOWN : M5_ACTION_UP;
    int dpad_idx = -1;
    int kc = map_sdl_controller_button(e->button, &dpad_idx);

    pthread_mutex_lock(&g_in_mtx);
    if (e->button == SDL_CONTROLLER_BUTTON_START) g_btn_start_held = pressed;
    if (e->button == SDL_CONTROLLER_BUTTON_BACK)  g_btn_select_held = pressed;
    if (g_btn_start_held && g_btn_select_held) {
        g_stats.quit_requested = 1;
        if (out_quit) *out_quit = 1;
    }

    if (kc != 0) {
        push_key_locked(1, M5_SOURCE_GAMEPAD | M5_SOURCE_KEYBOARD, action, kc, 0);
    }
    if (dpad_idx >= 0) {
        g_dpad_dir[dpad_idx] = pressed;
        update_hat_axes_locked(1);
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
            if ((v == 0.0f && g_axes[M5_AXIS_X] != 0.0f) || fabsf(v - g_axes[M5_AXIS_X]) > 1e-3f) {
                g_axes[M5_AXIS_X] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_LEFTY: {
            float v = apply_deadzone(raw, dz);
            if ((v == 0.0f && g_axes[M5_AXIS_Y] != 0.0f) || fabsf(v - g_axes[M5_AXIS_Y]) > 1e-3f) {
                g_axes[M5_AXIS_Y] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_RIGHTX: {
            float v = apply_deadzone(raw, dz);
            int axis = (g_cfg.right_stick_mode == M5_RSTICK_RX_RY) ? M5_AXIS_RX : M5_AXIS_Z;
            if ((v == 0.0f && g_axes[axis] != 0.0f) || fabsf(v - g_axes[axis]) > 1e-3f) {
                g_axes[axis] = v;
                push_joy_motion_locked(1);
            }
            break;
        }
        case SDL_CONTROLLER_AXIS_RIGHTY: {
            float v = apply_deadzone(raw, dz);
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
                push_key_locked(1, M5_SOURCE_GAMEPAD, M5_ACTION_DOWN, M5_KEYCODE_BUTTON_L2, 0);
            } else if (g_l2_digital && trig < 0.3f) {
                g_l2_digital = 0;
                push_key_locked(1, M5_SOURCE_GAMEPAD, M5_ACTION_UP, M5_KEYCODE_BUTTON_L2, 0);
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
                push_key_locked(1, M5_SOURCE_GAMEPAD, M5_ACTION_DOWN, M5_KEYCODE_BUTTON_R2, 0);
            } else if (g_r2_digital && trig < 0.3f) {
                g_r2_digital = 0;
                push_key_locked(1, M5_SOURCE_GAMEPAD, M5_ACTION_UP, M5_KEYCODE_BUTTON_R2, 0);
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
        g_axes[M5_AXIS_X] = (float)(g_kb_wasd[3] - g_kb_wasd[2]);
        g_axes[M5_AXIS_Y] = (float)(g_kb_wasd[1] - g_kb_wasd[0]);
        push_joy_motion_locked(1);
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
    g_axes[axis] = value;
    push_joy_motion_locked(device_id);
    pthread_mutex_unlock(&g_in_mtx);
}

void m5_input_push_touch(int action, int pointer_id, float x, float y) {
    pthread_mutex_lock(&g_in_mtx);
    push_touch_locked(action, pointer_id, x, y);
    pthread_mutex_unlock(&g_in_mtx);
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
