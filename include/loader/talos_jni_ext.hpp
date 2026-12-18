#ifndef TALOS_JNI_EXT_HPP
#define TALOS_JNI_EXT_HPP

#include "loader/m2_runtime.h"
#include <jnivm.h>
#include <memory>
#include <string>

/* Public C++ helpers for game-specific plugins registering custom JNI hooks
 * from m2_config_t::on_register_jni(void *jnivm_env, void *user_data). */

inline jnivm::ENV *talos_jni_env(void *jnivm_env) {
    return static_cast<jnivm::ENV *>(jnivm_env);
}

inline std::shared_ptr<jnivm::String> talos_jni_make_string(jnivm::ENV *env, const std::string &val) {
    auto s = std::make_shared<jnivm::String>(val);
    if (env) {
        s->clazz = env->GetClass("java/lang/String");
    }
    return s;
}

inline std::string talos_jni_str_or(const std::shared_ptr<jnivm::String> &s, const char *fallback = "") {
    return s ? std::string(*s) : std::string(fallback ? fallback : "");
}

std::shared_ptr<jnivm::Object> talos_jni_get_unity_player(void);

/* Wrapper-facing bridges to the M2 runtime (used by game ports' JNI hooks). */
void talos_jni_send_unity_message(jnivm::ENV *env, const char *go, const char *method, const char *arg);
std::shared_ptr<jnivm::Method> talos_jni_find_registered_native(const std::shared_ptr<jnivm::Class> &cl,
                                                                const char *name,
                                                                const char *sig);
std::shared_ptr<jnivm::Object> talos_jni_get_activity(void);

#endif /* TALOS_JNI_EXT_HPP */
