#ifndef LOADER_TALOS_ENGINE_H
#define LOADER_TALOS_ENGINE_H

#include "loader/apk_inspect.h"
#include "loader/m2_runtime.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Static engine descriptor (mirrors egl_backend_desc_t: const table, no dlopen). */
typedef struct talos_engine_desc_s {
    const char        *id;               /* "unity", "native_activity", "cocos2dx", "sdl" */
    const char        *label;            /* "UnityPlayer", "NativeActivity", "Cocos2d-x", "SDL" */
    m2_runtime_mode_t  mode;             /* runtime mode serviced by this descriptor */
    apk_engine_kind_t  apk_kind;         /* APK manifest detection kind */
    int                auto_select;      /* 1 = APK detection switches runtime_mode to mode */
    const char        *default_activity; /* JNI class name, '/' separated */
    const char *const *default_libs;      /* ordered default .so names, or NULL */
    size_t             default_lib_count; /* 0 when default_libs is NULL */
    const char        *default_lib_dir;   /* fallback lib dir when none configured, or NULL */
    void (*register_classes)(void *jnivm_env);
    void (*hook_classes)(void *jnivm_env);
    void (*instantiate)(void *jnivm_env);
    int  (*boot)(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                 void *jnivm_env, void *user_data);
    /* Plain-text M2-only PASS line; "{frames}" expands to the rendered frame
     * count. Never used as a printf format. NULL = no descriptor line. */
    const char        *m2_pass_message;
} talos_engine_desc_t;

const talos_engine_desc_t *talos_engine_find(const char *id);
const talos_engine_desc_t *talos_engine_find_mode(m2_runtime_mode_t mode);
const talos_engine_desc_t *talos_engine_find_apk_kind(apk_engine_kind_t kind);
const talos_engine_desc_t *talos_engine_default(void);
size_t talos_engine_count(void);
const talos_engine_desc_t *talos_engine_at(size_t index);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_ENGINE_H */
