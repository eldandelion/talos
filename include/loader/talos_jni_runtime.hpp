#ifndef TALOS_JNI_RUNTIME_HPP
#define TALOS_JNI_RUNTIME_HPP

#include "loader/talos_config.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Install `[jni.hooks]` entries onto the jnivm ENV. `jnivm_env` must be a
 * `jnivm::ENV*`. Existing Method/Field entries matched by (name, signature,
 * _static) are overridden so talos.ini can replace built-in stubs.
 * Returns the number of hooks installed, or -1 on invalid arguments. */
int  talos_jni_runtime_register_hooks(void *jnivm_env, const talos_jni_hook_entry_t *hooks, size_t count);

/* --generate-config probe tracing. When enabled, JNI bridge wrappers record
 * probes for members with no native implementation. */
void talos_jni_trace_enable(const char *output_ini_path, const char *apk_path,
                            const char *package_name, const char *activity_class);

/* Record a single probe (deduplicated). No-op unless tracing is enabled.
 * `signature` is the JNI method signature e.g. "(II)I" or field type e.g. "I". */
void talos_jni_trace_record_probe(talos_jni_hook_kind_t kind, const char *class_name,
                                  const char *member_name, const char *signature);

/* Returns non-zero while probe tracing is active. */
int  talos_jni_trace_is_enabled(void);

/* Write recorded probes to the output path as a starter talos.ini.
 * Returns 0 on success (or when tracing is disabled), -1 on write failure. */
int  talos_jni_trace_flush_to_file(void);

/* Clear all trace state (enabled flag, output paths, recorded probes). */
void talos_jni_trace_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* TALOS_JNI_RUNTIME_HPP */
