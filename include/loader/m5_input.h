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

int  m5_input_get_controller_count(void);
void m5_input_get_stats(m5_input_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M5_INPUT_H */
