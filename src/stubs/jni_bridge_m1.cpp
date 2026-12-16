#include "jni/jni_softfp_hooks.h"
#include "jni/jni_vm_common.hpp"
#include "loader/jni_and_stubs.h"

static std::unique_ptr<jnivm::VM> g_vm;

int jni_bridge_init(void) {
    if (g_vm) {
        return 0;
    }
    g_vm = jni_vm_create(jni_install_softfp_hooks);

    /* Pre-declare core Unity Android entry classes for M1 JNI_OnLoad verification */
    auto env = g_vm->GetEnv();
    env->GetClass("com/unity3d/player/NativeLoader");
    env->GetClass("com/unity3d/player/UnityPlayer");
    env->GetClass("com/unity3d/player/ReflectionHelper");
    env->GetClass("bitter/jnibridge/JNIBridge");
    env->GetClass("org/fmod/FMODAudioDevice");
    return 0;
}

void jni_bridge_shutdown(void) {
    jni_vm_destroy(g_vm);
}

void *jni_bridge_get_javavm_softfp(void) {
    return g_vm ? (void *)g_vm->GetJavaVM() : nullptr;
}

void *jni_bridge_get_jnienv_softfp(void) {
    if (!g_vm) return nullptr;
    JNIEnv *env = nullptr;
    g_vm->GetJavaVM()->AttachCurrentThread(&env, nullptr);
    return (void *)env;
}
