#ifndef LOADER_TALOS_APP_H
#define LOADER_TALOS_APP_H

#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m4_audio.h"
#include "loader/m5_input.h"
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TALOS_MAX_MODULES 16

typedef struct {
    const char                *app_name;                  /* Window title / banner (default "Talos") */
    const char                *package_name;              /* Android package name (default "com.example.app") */
    const char                *activity_class;            /* Android Activity JNI/Java class */
    int                        version_code;              /* PackageInfo.versionCode (default 1) */
    const char                *version_name;              /* PackageInfo.versionName (default "1.0") */
    int                        default_width;             /* Default framebuffer width (default 480) */
    int                        default_height;            /* Default framebuffer height (default 320) */
    int                        default_dpi;               /* Default display DPI (default 160) */
    const char *const         *default_libs;              /* Ordered .so names inside <lib-dir> */
    size_t                     default_lib_count;         /* 0 -> libmain.so, libunity.so, libil2cpp.so */
    const char                *default_lib_dir;           /* Optional fallback lib dir when positional arg omitted */
    const char                *default_apk_path;          /* Optional fallback APK path */
    const char                *default_obb_path;          /* Optional fallback OBB path */
    const char                *default_assets_dir;        /* Optional fallback APK assets/ dir */
    m2_runtime_mode_t          runtime_mode;              /* UnityPlayer, ANativeActivity, or Cocos2d-x boot mode */
    int                        default_gles_major;        /* <= 0 defaults to 3 */
    const char                *il2cpp_lib_name;           /* Optional IL2CPP lib name for GC bridge */
    const char                *gamepad_name;              /* Reported Android InputDevice name */
    m5_right_stick_mode_t      right_stick_mode;          /* Right-stick axis mapping */
    const m5_control_profile_t *control_profile;          /* Optional wrapper-default control bindings */
    const m2_device_profile_t *device_profile;            /* Optional ro.product / Build.* identity */
    const m2_unity_setting_t  *extra_settings;            /* Optional UnityPlayer.getSettings entries */
    size_t                     extra_setting_count;
    const char *const         *denied_class_prefixes;     /* Optional FindClass deny prefixes */
    size_t                     denied_class_prefix_count;

    int  (*on_modules_loaded)(so_module *mods, size_t mod_count, void *user_data);
    void (*on_register_jni)(void *jnivm_env, void *user_data);
    int  (*on_boot_and_run)(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                            void *jnivm_env, void *user_data);
    void (*on_filter_input)(m2_input_event_t *ev, void *user_data);
    /* Return >0 = argv entries consumed, 0 = unrecognized, <0 = invalid/error. */
    int  (*on_parse_arg)(int argc, char **argv, int index, void *user_data);
    void (*print_extra_usage)(FILE *out, const char *prog, void *user_data);
    void                      *user_data;
} talos_game_profile_t;

int talos_run_cli(int argc, char **argv, const talos_game_profile_t *profile);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_APP_H */
