#ifndef LOADER_M2_RUNTIME_H
#define LOADER_M2_RUNTIME_H

#include "loader/so_util.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define M2_INPUT_MAX_AXES 32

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
    int32_t         pointer_ids[2];
    float           x[2];
    float           y[2];
    int32_t         button_state;
    int32_t         tool_type;
    int64_t         event_time_ms;
    float           axes[M2_INPUT_MAX_AXES];
} m2_input_event_t;

typedef struct {
    const char *lib_dir;
    const char *apk_path;
    const char *obb_path;
    const char *data_dir;
    const char *dump_jni_path;
    int         frames; /* >0: N frames, 0: continuous until quit/kill, <0: default 5 */
    int         use_external_egl; /* 1 = caller registered M3 EGL/GLES backend */
    int         keep_occlusion_culling; /* 0 (default) = bypass broken dynamic Umbra Z-test while keeping static PVS */
    void      (*on_frame_poll)(int *out_quit_requested);
    uint32_t  (*get_swap_count)(void);
    uint32_t  (*get_draw_count)(void);
    int       (*pop_input_event)(m2_input_event_t *out_ev);
    int       (*pop_focus_event)(int *out_has_focus);
    int       (*is_gamepad_present)(void);
    const char *(*get_gamepad_name)(int device_id);
    void      (*on_input_injected)(void);
} m2_config_t;

/* Headless EGL 1.4 + ABI_SOFTFP GLESv2 shim table (M2, replaced by KMSDRM/Mali in M3). */
const so_default_dynlib *egl_gles_m2_get_entries(size_t *out_count);
uintptr_t egl_gles_m2_lookup(const char *name);
uint32_t egl_m2_get_swap_count(void);
uint32_t gl_m2_get_draw_count(void);
void egl_gles_m2_reset_counters(void);

/* Boehm GC bridge (il2cpp_init interposition + GC_add_roots + collection test). */
int  gc_bridge_init(so_module *il2cpp_mod);
int  gc_bridge_is_initialized(void);
int  gc_bridge_verify_roots_and_collect(void);

/* M2 libjnivm + Android runtime orchestration. */
int   jni_m2_init(const m2_config_t *cfg);
void  jni_m2_shutdown(void);
void *jni_m2_get_javavm_softfp(void);
void *jni_m2_get_jnienv_softfp(void);
int   jni_m2_boot_and_run(so_module mods[3], const m2_config_t *cfg);
int   jni_m2_get_rendered_frames(void);
void  jni_m2_dump_classes(const char *out_path);
int   jni_m2_get_denied_probe_count(void);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M2_RUNTIME_H */
