#ifndef LOADER_JNI_AND_STUBS_H
#define LOADER_JNI_AND_STUBS_H

#include "loader/so_util.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize libjnivm + softfp-safe JavaVM/JNIEnv wrappers for M1. */
int jni_bridge_init(void);
void jni_bridge_shutdown(void);
void *jni_bridge_get_javavm_softfp(void);
void *jni_bridge_get_jnienv_softfp(void);
void jni_bridge_dump_classes(const char *out_path);

/* Lookup / table accessors for EGL, NDK, and softfp math stubs. */
uintptr_t egl_m1_lookup(const char *name);
uintptr_t ndk_m1_lookup(const char *name);
uintptr_t softfp_math_lookup(const char *name);
const so_default_dynlib *egl_m1_get_entries(size_t *out_count);
const so_default_dynlib *ndk_m1_get_entries(size_t *out_count);
const so_default_dynlib *softfp_math_get_entries(size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_JNI_AND_STUBS_H */
