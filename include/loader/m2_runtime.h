#ifndef LOADER_M2_RUNTIME_H
#define LOADER_M2_RUNTIME_H

#include "loader/so_util.h"
#include "graphics/egl_common.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define M2_INPUT_MAX_AXES     32
#define M2_INPUT_MAX_POINTERS 8

/* Android SensorManager sensor types exposed via m2_config_t::poll_sensor_sample. */
#define M2_SENSOR_ACCELEROMETER 1
#define M2_SENSOR_GYROSCOPE     4
#define M2_SENSOR_GRAVITY       9

typedef enum {
    M2_INPUT_NONE   = 0,
    M2_INPUT_KEY    = 1,
    M2_INPUT_MOTION = 2
} m2_input_type_t;

typedef struct {
    m2_input_type_t type;
    int32_t         device_id;
    int32_t         source;
    int32_t         action;
    int32_t         keycode;
    int32_t         meta_state;
    int32_t         repeat_count;
    int32_t         pointer_count;
    int32_t         pointer_ids[M2_INPUT_MAX_POINTERS];
    float           x[M2_INPUT_MAX_POINTERS];
    float           y[M2_INPUT_MAX_POINTERS];
    int32_t         button_state;
    int32_t         tool_type;
    int64_t         event_time_ms;
    float           axes[M2_INPUT_MAX_AXES];
} m2_input_event_t;

typedef enum {
    M2_SETTING_BOOL   = 0,
    M2_SETTING_INT    = 1,
    M2_SETTING_STRING = 2
} m2_unity_setting_type_t;

typedef struct {
    const char             *key;
    m2_unity_setting_type_t type;
    int                     bool_val;
    int                     int_val;
    const char             *str_val;
} m2_unity_setting_t;

typedef struct {
    const char *model;        /* e.g. "ARM Linux" */
    const char *manufacturer; /* e.g. "Talos" */
    const char *device;       /* e.g. "armhf" */
    const char *hardware;     /* e.g. "armhf" */
    const char *abi;          /* e.g. "armeabi-v7a" */
    const char *build_id;     /* e.g. "MRA58K" */
    const char *release;      /* e.g. "6.0" */
    const char *incremental;  /* e.g. "1.0" */
    int         sdk_int;      /* <= 0 defaults to 23 */
} m2_device_profile_t;

typedef enum {
    M2_RUNTIME_UNITY           = 0,
    M2_RUNTIME_NATIVE_ACTIVITY = 1,
    M2_RUNTIME_COCOS2DX        = 2,
    M2_RUNTIME_SDL             = 3
} m2_runtime_mode_t;

typedef struct m2_config_s {
    const char *lib_dir;
    const char *apk_path;
    const char *obb_path;
    const char *data_dir;
    const char *assets_dir;
    const char *dump_jni_path;
    int         frames; /* >0: N frames, 0: continuous until quit/kill, <0: default 5 */
    int         use_external_egl; /* 1 = caller registered M3 EGL/GLES backend */
    m2_runtime_mode_t runtime_mode;

    /* Game-agnostic Android & Unity metadata */
    const char                *package_name;      /* Default "com.example.app" */
    const char                *activity_class;    /* Default "com/unity3d/player/UnityPlayerActivity" */
    int                        version_code;      /* <= 0 defaults to 1 */
    const char                *version_name;      /* Default "1.0" */
    int                        display_width;     /* <= 0 defaults to 480 */
    int                        display_height;    /* <= 0 defaults to 320 */
    int                        display_dpi;       /* <= 0 defaults to 160 */
    const char                *il2cpp_lib_name;   /* Optional basename e.g. "libil2cpp.so"; NULL scans mods */
    const m2_device_profile_t *device_profile;
    const m2_unity_setting_t  *extra_settings;
    size_t                     extra_setting_count;
    const char *const         *denied_class_prefixes;
    size_t                     denied_class_prefix_count;

    /* Game-specific hook extension callbacks */
    int       (*on_modules_loaded)(so_module *mods, size_t mod_count, void *user_data);
    void      (*on_register_jni)(void *jnivm_env, void *user_data);
    int       (*on_boot_and_run)(so_module *mods, size_t mod_count, const struct m2_config_s *cfg,
                                 void *jnivm_env, void *user_data);
    void      (*on_filter_input)(m2_input_event_t *ev, void *user_data);
    void       *hook_user_data;

    /* INI-driven runtime JNI hooks and --generate-config trace */
    const char *generate_config_path;
    const void *jni_hooks;       /* talos_jni_hook_entry_t* (opaque to keep C header clean) */
    size_t      jni_hook_count;

    void      (*on_frame_poll)(int *out_quit_requested);
    int       (*pop_input_event)(m2_input_event_t *out_ev);
    int       (*pop_focus_event)(int *out_has_focus);
    int       (*is_gamepad_present)(void);
    const char *(*get_gamepad_name)(int device_id);
    void      (*on_input_injected)(void);
    int       (*poll_sensor_sample)(int sensor_type, float out_xyz[3], int64_t *out_timestamp_ns);
    uint32_t  (*get_swap_count)(void);
    uint32_t  (*get_draw_count)(void);
} m2_config_t;

/* Headless EGL 1.4 + ABI_SOFTFP GLESv2 shim table (M2, replaced by KMSDRM/Mali in M3). */
const so_default_dynlib *egl_gles_m2_get_entries(size_t *out_count);
uintptr_t egl_gles_m2_lookup(const char *name);
uint32_t egl_m2_get_swap_count(void);
uint32_t gl_m2_get_draw_count(void);
void egl_gles_m2_reset_counters(void);
const egl_backend_desc_t *egl_gles_m2_get_backend(void);

/* Boehm GC bridge (il2cpp_init interposition + GC_add_roots + collection test). */
int  gc_bridge_init(so_module *il2cpp_mod);
void gc_bridge_shutdown(void);
int  gc_bridge_is_initialized(void);
int  gc_bridge_verify_roots_and_collect(void);

/* M2 libjnivm + Android runtime orchestration. */
int   jni_m2_init(const m2_config_t *cfg);
void  jni_m2_shutdown(void);
void *jni_m2_get_javavm_softfp(void);
void *jni_m2_get_jnienv_softfp(void);
int   jni_m2_boot_and_run(so_module *mods, size_t mod_count, const m2_config_t *cfg);
int   talos_boot_native_activity(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                                 void *jnivm_env, void *user_data);
int   talos_native_activity_did_exit(void);
void  jni_m2_request_quit(void);
int   jni_m2_is_quit_requested(void);
int   jni_m2_get_rendered_frames(void);
void  jni_m2_dump_classes(const char *out_path);
int   jni_m2_get_denied_probe_count(void);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M2_RUNTIME_H */
