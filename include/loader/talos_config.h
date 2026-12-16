#ifndef LOADER_TALOS_CONFIG_H
#define LOADER_TALOS_CONFIG_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TALOS_CFG_MAX_STRING   512
#define TALOS_CFG_MAX_LIBS     16
#define TALOS_CFG_MAX_DENY     32
#define TALOS_CFG_MAX_HOOKS    64
#define TALOS_CFG_MAX_SETTINGS 32
#define TALOS_CFG_MAX_KV       256

typedef enum {
    TALOS_HOOK_METHOD        = 0,
    TALOS_HOOK_STATIC_METHOD = 1,
    TALOS_HOOK_FIELD         = 2,
    TALOS_HOOK_STATIC_FIELD  = 3
} talos_jni_hook_kind_t;

typedef struct {
    talos_jni_hook_kind_t kind;
    char *class_name;
    char *member_name;
    char *signature;
    char *return_spec;
} talos_jni_hook_entry_t;

typedef struct {
    char *section;
    char *key;
    char *value;
} talos_config_kv_t;

typedef struct {
    /* Directory part of the loaded INI path (anchors relative [paths]). */
    char base_dir[1024];

    /* [app] */
    char name[TALOS_CFG_MAX_STRING];
    char package[TALOS_CFG_MAX_STRING];
    char activity[TALOS_CFG_MAX_STRING];
    int  version_code;
    char version_name[64];
    char runtime_mode[32];
    int  width;
    int  height;
    int  dpi;
    int  gles;
    int  frames;
    int  vsync;
    int  fullscreen;
    char device_model[TALOS_CFG_MAX_STRING];
    char device_manufacturer[TALOS_CFG_MAX_STRING];
    char device_hardware[TALOS_CFG_MAX_STRING];
    char device_abi[32];
    int  sdk_int;

    /* [libraries] */
    char order[TALOS_CFG_MAX_LIBS][128];
    size_t order_count;
    char il2cpp_lib[128];

    /* [paths] */
    char data_dir[TALOS_CFG_MAX_STRING];
    char obb[TALOS_CFG_MAX_STRING];
    char assets_dir[TALOS_CFG_MAX_STRING];
    char apk[TALOS_CFG_MAX_STRING];

    /* [jni.deny] */
    char *deny_prefixes[TALOS_CFG_MAX_DENY];
    size_t deny_count;

    /* [jni.settings] */
    talos_config_kv_t settings[TALOS_CFG_MAX_SETTINGS];
    size_t settings_count;

    /* [jni.hooks] */
    talos_jni_hook_entry_t hooks[TALOS_CFG_MAX_HOOKS];
    size_t hook_count;

    /* Generic KV store for any section */
    talos_config_kv_t kv[TALOS_CFG_MAX_KV];
    size_t kv_count;
} talos_config_t;

int  talos_config_load(const char *path, talos_config_t *cfg);
void talos_config_free(talos_config_t *cfg);
const char *talos_config_get_value(const talos_config_t *cfg, const char *section, const char *key);
size_t talos_config_get_section(const talos_config_t *cfg, const char *section,
                                const talos_config_kv_t **out_items, size_t max_items);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_CONFIG_H */
