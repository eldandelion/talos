#ifndef LOADER_M5_INPUT_H
#define LOADER_M5_INPUT_H

#include "loader/m2_runtime.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical Android InputDevice source bitmasks */
#define M5_SOURCE_KEYBOARD        0x00000101
#define M5_SOURCE_DPAD            0x00000201
#define M5_SOURCE_GAMEPAD         0x00000401
#define M5_SOURCE_TOUCHSCREEN     0x00001002
#define M5_SOURCE_JOYSTICK        0x01000010

/* Android KeyEvent / MotionEvent actions */
#define M5_ACTION_DOWN            0
#define M5_ACTION_UP              1
#define M5_ACTION_MOVE            2
#define M5_ACTION_CANCEL          3
#define M5_ACTION_POINTER_DOWN    5
#define M5_ACTION_POINTER_UP      6

/* Android packed MotionEvent action layout: (pointer_index << 8) | masked_action */
#define M5_ACTION_MASK                0xFF
#define M5_ACTION_POINTER_INDEX_SHIFT 8
#define M5_ACTION_POINTER_INDEX_MASK  0xFF00

/* Touch pointer id ranges (disjoint): physical fingers 0..31, virtual 64..79 */
#define M5_PHYS_POINTER_ID_BASE   0
#define M5_PHYS_POINTER_ID_MAX    31
#define M5_VIRT_POINTER_ID_BASE   64
#define M5_VIRT_POINTER_ID_MAX    79

/* Canonical Android MotionEvent axes */
#define M5_AXIS_X                 0
#define M5_AXIS_Y                 1
#define M5_AXIS_Z                 11
#define M5_AXIS_RX                12
#define M5_AXIS_RY                13
#define M5_AXIS_RZ                14
#define M5_AXIS_HAT_X             15
#define M5_AXIS_HAT_Y             16
#define M5_AXIS_LTRIGGER          17
#define M5_AXIS_RTRIGGER          18
#define M5_AXIS_GAS               22
#define M5_AXIS_BRAKE             23

/* Canonical Android KeyCodes for gamepad controls */
#define M5_KEYCODE_BACK           4
#define M5_KEYCODE_DPAD_UP        19
#define M5_KEYCODE_DPAD_DOWN      20
#define M5_KEYCODE_DPAD_LEFT      21
#define M5_KEYCODE_DPAD_RIGHT     22
#define M5_KEYCODE_BUTTON_A       96
#define M5_KEYCODE_BUTTON_B       97
#define M5_KEYCODE_BUTTON_X       99
#define M5_KEYCODE_BUTTON_Y       100
#define M5_KEYCODE_BUTTON_L1      102
#define M5_KEYCODE_BUTTON_R1      103
#define M5_KEYCODE_BUTTON_L2      104
#define M5_KEYCODE_BUTTON_R2      105
#define M5_KEYCODE_BUTTON_THUMBL  106
#define M5_KEYCODE_BUTTON_THUMBR  107
#define M5_KEYCODE_BUTTON_START   108
#define M5_KEYCODE_BUTTON_SELECT  109

/* Control-profile limits */
#define M5_MAX_LAYERS               8
#define M5_MAX_BINDINGS_PER_LAYER  32
#define M5_MAX_STICKS              3
#define M5_LAYER_NAME_MAX          32

/* Defaults applied by control-profile consumers */
#define M5_DEFAULT_CURSOR_SPEED_PX 240.0f
#define M5_DEFAULT_MAX_TILT_G      1.0f
#define M5_DEFAULT_MAX_RAD_S       2.0f

/* Logical gamepad buttons (including d-pad aliases resolved by
 * m5_button_from_name). "guide" is an alias of "back" and both refer to the
 * Android BACK button emitted by the SDL guide button. */
typedef enum {
    M5_BTN_NONE = -1,
    M5_BTN_A = 0,
    M5_BTN_B,
    M5_BTN_X,
    M5_BTN_Y,
    M5_BTN_L1,
    M5_BTN_R1,
    M5_BTN_L2,
    M5_BTN_R2,
    M5_BTN_L3,
    M5_BTN_R3,
    M5_BTN_START,
    M5_BTN_SELECT,
    M5_BTN_GUIDE,
    M5_BTN_UP,
    M5_BTN_DOWN,
    M5_BTN_LEFT,
    M5_BTN_RIGHT,
    M5_BTN_BACK,
    M5_BTN_COUNT
} m5_button_id_t;

typedef enum {
    M5_STICK_LEFT = 0,
    M5_STICK_RIGHT = 1,
    M5_STICK_DPAD = 2
} m5_stick_id_t;

typedef enum {
    M5_BIND_NONE = 0,
    M5_BIND_PASSTHROUGH,
    M5_BIND_KEY,
    M5_BIND_TOUCH,
    M5_BIND_SWIPE,
    M5_BIND_LAYER_HOLD,
    M5_BIND_LAYER_TOGGLE,
    M5_BIND_CURSOR,
    M5_BIND_BLOCK
} m5_bind_action_t;

typedef struct {
    m5_button_id_t   button;
    m5_bind_action_t action;
    int              keycode;      /* M5_BIND_KEY: Android keycode */
    float            norm_x;       /* M5_BIND_TOUCH/SWIPE: start point [0,1] */
    float            norm_y;
    float            norm_x2;      /* M5_BIND_SWIPE: end point [0,1] */
    float            norm_y2;
    int              duration_ms;  /* M5_BIND_SWIPE: duration (min 1 ms) */
    int              target_layer; /* M5_BIND_LAYER_HOLD/TOGGLE: layer index 1..7 */
} m5_button_binding_t;

typedef enum {
    M5_STICK_PASSTHROUGH = 0,
    M5_STICK_TOUCH_JOYSTICK,
    M5_STICK_TOUCH_DRAG,
    M5_STICK_SENSOR_ACCEL,
    M5_STICK_SENSOR_GYRO
} m5_stick_mode_t;

typedef struct {
    m5_stick_mode_t mode;
    float           center_x;    /* touch_joystick: normalized center */
    float           center_y;
    float           radius_x;    /* touch_joystick: normalized radius */
    float           radius_y;
    float           anchor_x;    /* touch_drag: normalized start point */
    float           anchor_y;
    float           sensitivity; /* touch_drag: normalized units per second */
    int             recenter;    /* touch_joystick/touch_drag: lift on release */
    float           max_tilt_g;  /* sensor_accel: default 1.0 */
    float           max_rad_s;   /* sensor_gyro: default 2.0 */
    int             invert_x;    /* sensor_accel/sensor_gyro */
    int             invert_y;
} m5_stick_profile_t;

typedef struct {
    char                name[M5_LAYER_NAME_MAX];
    int                 suppress_unmapped;
    m5_button_binding_t buttons[M5_MAX_BINDINGS_PER_LAYER];
    size_t              button_count;
} m5_layer_profile_t;

typedef struct {
    int            enabled;
    int            start_active;
    m5_button_id_t hotkey_btn;       /* single hotkey or first chord button */
    m5_button_id_t hotkey_chord_btn; /* second chord button or M5_BTN_NONE */
    m5_stick_id_t  stick;            /* driving stick (default LEFT) */
    float          speed_px_per_sec; /* default 240, > 0, <= 2000 */
    int            log_coords;       /* emit throttled [M5-CURSOR] logs */
} m5_cursor_config_t;

typedef struct {
    int   accel_enabled;
    int   gyro_enabled;
    float smoothing; /* 0..1, 0 = raw */
} m5_sensor_config_t;

typedef struct {
    m5_layer_profile_t layers[M5_MAX_LAYERS]; /* layers[0] is the base layer */
    size_t             layer_count;
    m5_stick_profile_t sticks[M5_MAX_STICKS];
    m5_cursor_config_t cursor;
    m5_sensor_config_t sensor;
} m5_control_profile_t;

typedef enum {
    M5_RSTICK_Z_RZ  = 0, /* Standard Android InputDevice right stick: AXIS_Z (11) / AXIS_RZ (14) */
    M5_RSTICK_RX_RY = 1  /* Unity 5.x / Xbox-mapped right stick: AXIS_RX (12) / AXIS_RY (13) */
} m5_right_stick_mode_t;

typedef struct {
    int                   width;              /* Display width for pointer/touch scaling (default 480) */
    int                   height;             /* Display height for pointer/touch scaling (default 320) */
    float                 stick_deadzone;     /* Normalized deadzone in [0, 0.5] (default 0.08) */
    const char           *controller_db_path; /* Optional path to gamecontrollerdb.txt */
    int                   enable_sdl;         /* 1 = initialize SDL_INIT_GAMECONTROLLER (default 1) */
    int                   virtual_gamepad;    /* 1 = report virtual gamepad profile even when 0 physical pads open */
    const char           *gamepad_name;       /* Optional InputDevice.getName() string (default "Generic Gamepad") */
    m5_right_stick_mode_t right_stick_mode;   /* Right-stick axis mapping (default M5_RSTICK_Z_RZ) */
    const m5_control_profile_t *control_profile; /* Optional declarative bindings (copied by value) */
} m5_input_config_t;

typedef struct {
    uint32_t sdl_events_polled;
    uint32_t key_events_queued;
    uint32_t motion_events_queued;
    uint32_t touch_events_queued;
    uint32_t events_injected;
    uint32_t controller_count;
    uint32_t quit_requested;
} m5_input_stats_t;

int  m5_input_init(const m5_input_config_t *cfg);
void m5_input_shutdown(void);
int  m5_input_is_initialized(void);

/* Poll SDL2 events, map to Android events, and check quit/hotkey/focus transitions. */
void m5_input_poll_sdl_events(int *out_quit_requested);

/* Callbacks compatible with m2_config_t */
int         m5_input_pop_event(m2_input_event_t *out_ev);
int         m5_input_pop_focus_event(int *out_has_focus);
int         m5_input_is_gamepad_present(void);
const char *m5_input_get_gamepad_name(int device_id);
void        m5_input_notify_injected(void);

/* Programmatic event injection for testing and virtual control binding.
 * Touch events feed the shared multi-pointer touch table (max
 * M2_INPUT_MAX_POINTERS active pointers): pass an unpacked action
 * (DOWN/UP/MOVE/CANCEL); ACTION_POINTER_DOWN/UP packing and pointer
 * compaction are derived from the table, and 9th+ pointers are dropped. */
void m5_input_push_key(int device_id, int source, int action, int keycode, int meta);
void m5_input_push_joy_axis(int device_id, int axis, float value);
void m5_input_push_touch(int action, int pointer_id, float x, float y);
void m5_input_push_button(m5_button_id_t btn, int pressed);
void m5_input_push_sensor(int sensor_type, float x, float y, float z, int64_t timestamp_ns);

/* Declarative control-profile engine */
void m5_input_set_control_profile(const m5_control_profile_t *profile);
void m5_input_tick(uint32_t now_ms); /* advances timers/swipes/sticks/cursor; dt clamped [0,100] ms */
void m5_input_get_cursor_state(int *out_visible, float *out_norm_x, float *out_norm_y, int *out_pressed);
int  m5_input_get_sensor_sample(int sensor_type, float out_xyz[3], int64_t *out_timestamp_ns);

/* Name parsers shared with CLI/INI config modules. Return M5_BTN_NONE / -1 on error. */
m5_button_id_t m5_button_from_name(const char *name);
int m5_hotkey_parse(const char *spec, m5_button_id_t *out_btn, m5_button_id_t *out_chord_btn);

int  m5_input_get_controller_count(void);
void m5_input_get_stats(m5_input_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M5_INPUT_H */
