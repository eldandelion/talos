#ifndef LOADER_APK_INSPECT_H
#define LOADER_APK_INSPECT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APK_ENGINE_UNKNOWN = 0,
    APK_ENGINE_UNITY   = 1,
    APK_ENGINE_NATIVE_ACTIVITY = 2,
    APK_ENGINE_SDL     = 3,
    APK_ENGINE_COCOS2DX = 4
} apk_engine_kind_t;

typedef struct {
    char              package_name[256];
    int               version_code;
    char              version_name[64];
    char              activity_class[256];
    char              native_lib_name[128];
    int               has_code;
    apk_engine_kind_t engine_kind;
    int               has_embedded_obb;
    char              selected_abi[32];
} apk_manifest_info_t;

int apk_inspect_archive(const char *apk_path, apk_manifest_info_t *out_info);
int apk_extract_libs_cached(const char *apk_path, const char *data_dir,
                            const apk_manifest_info_t *info,
                            char *out_lib_dir, size_t out_lib_dir_sz,
                            char out_libs[][128], size_t max_libs, size_t *out_lib_count);
int apk_find_obb(const char *apk_path, const apk_manifest_info_t *info,
                 char *out_obb_path, size_t out_obb_sz);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_APK_INSPECT_H */
