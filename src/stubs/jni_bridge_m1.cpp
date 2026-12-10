#include "jni/jni_softfp_hooks.h"
#include "loader/jni_and_stubs.h"

#include <jnivm.h>
#include <memory>

static std::unique_ptr<jnivm::VM> g_vm;

int jni_bridge_init(void) {
    if (g_vm) {
        return 0;
    }
    g_vm.reset(new jnivm::VM(true /* skipInit */, false /* ReturnNull */));
    g_vm->AddHook(jni_install_softfp_hooks);
    g_vm->initialize();

    /* Pre-declare core Unity Android entry classes for M1 JNI_OnLoad verification */
    auto env = g_vm->GetEnv();
    env->GetClass("com/unity3d/player/NativeLoader");
    env->GetClass("com/unity3d/player/UnityPlayer");
    env->GetClass("com/unity3d/player/ReflectionHelper");
    env->GetClass("com/madfingergames/unityplayer/MFUnityPlayerActivity");
    env->GetClass("bitter/jnibridge/JNIBridge");
    env->GetClass("org/fmod/FMODAudioDevice");
    return 0;
}

void jni_bridge_shutdown(void) {
    g_vm.reset();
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

void jni_bridge_dump_classes(const char *out_path) {
#ifdef JNI_DEBUG
    if (g_vm && out_path) {
        g_vm->GenerateClassDump(out_path);
    }
#else
    (void)out_path;
#endif
}
