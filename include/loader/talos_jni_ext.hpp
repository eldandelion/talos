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

std::shared_ptr<jnivm::Object> talos_jni_get_unity_player(void);

#endif /* TALOS_JNI_EXT_HPP */
