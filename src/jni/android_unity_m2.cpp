#include "jni/android_classes_m2_internal.hpp"
#include "loader/talos_jni_ext.hpp"

#include <memory>
#include <mutex>
#include <string>

namespace {

struct JavaNativeLoader : jnivm::Extends<jnivm::Object> {};
struct JavaReflectionHelper : jnivm::Extends<jnivm::Object> {};
struct JavaJNIBridge : jnivm::Extends<jnivm::Object> {};
struct JavaWWW : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::Array<jnivm::Object>> unused_guard;
    void start() {}
    void join() {}
    jboolean isAlive() const { return JNI_FALSE; }
};
struct JavaUnityWebRequest : jnivm::Extends<jnivm::Object> {
    void run() {}
};
struct JavaFMODAudioDevice : jnivm::Extends<jnivm::Object> {
    void start() {}
    void stop() {}
    void close() {}
    jboolean isRunning() const { return JNI_FALSE; }
    jint startAudioRecord(jint, jint, jint) { return 0; }
    void stopAudioRecord() {}
};
} /* namespace */

void register_unity_core_types(jnivm::ENV *env) {
    env->GetClass<JavaNativeLoader>("com/unity3d/player/NativeLoader");
    env->GetClass<JavaReflectionHelper>("com/unity3d/player/ReflectionHelper");
    env->GetClass<JavaJNIBridge>("bitter/jnibridge/JNIBridge");
    env->GetClass<JavaWWW>("com/unity3d/player/WWW");
    env->GetClass<JavaUnityWebRequest>("com/unity3d/player/UnityWebRequest");
    env->GetClass<JavaFMODAudioDevice>("org/fmod/FMODAudioDevice");
}

void hook_unity_core(jnivm::ENV *env) {
    auto rh_cl = env->GetClass("com/unity3d/player/ReflectionHelper");
    rh_cl->Hook(env, "getConstructorID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                            std::shared_ptr<jnivm::String> sig) -> std::shared_ptr<jnivm::Method> {
        if (!cl || !sig) return nullptr;
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jmethodID mid = je->GetMethodID(jc, "<init>", sig->c_str());
        if (!mid) return nullptr;
        jobject ref = je->ToReflectedMethod(jc, mid, JNI_FALSE);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Method>>::JNICast(e, ref) : nullptr;
    });
    {
        std::lock_guard<std::recursive_mutex> lock(rh_cl->mtx);
        for (auto &m : rh_cl->methods) {
            if (m && m->name == "getConstructorID" &&
                m->signature == "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Method;") {
                m->signature = "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Constructor;";
            }
        }
    }
    rh_cl->Hook(env, "getMethodID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                       std::shared_ptr<jnivm::String> name,
                                       std::shared_ptr<jnivm::String> sig,
                                       jboolean is_static) -> std::shared_ptr<jnivm::Method> {
        if (!cl || !name || !sig) return nullptr;
        if (auto found = find_method_relaxed(e, cl, *name, *sig, is_static)) {
            return found;
        }
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jmethodID mid = is_static ? je->GetStaticMethodID(jc, name->c_str(), sig->c_str())
                                  : je->GetMethodID(jc, name->c_str(), sig->c_str());
        if (!mid) return nullptr;
        jobject ref = je->ToReflectedMethod(jc, mid, is_static);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Method>>::JNICast(e, ref) : nullptr;
    });
    rh_cl->Hook(env, "getFieldID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                      std::shared_ptr<jnivm::String> name,
                                      std::shared_ptr<jnivm::String> sig,
                                      jboolean is_static) -> std::shared_ptr<jnivm::Field> {
        if (!cl || !name || !sig) return nullptr;
        if (auto found = find_field_relaxed(e, cl, *name, *sig, is_static)) {
            return found;
        }
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jfieldID fid = is_static ? je->GetStaticFieldID(jc, name->c_str(), sig->c_str())
                                 : je->GetFieldID(jc, name->c_str(), sig->c_str());
        if (!fid) return nullptr;
        jobject ref = je->ToReflectedField(jc, fid, is_static);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Field>>::JNICast(e, ref) : nullptr;
    });
    rh_cl->Hook(env, "newProxyInstance", +[](jint, std::shared_ptr<jnivm::Class>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });
    rh_cl->Hook(env, "newProxyInstance", +[](jint, std::shared_ptr<jnivm::Array<jnivm::Class>>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });

    auto jb_cl = env->GetClass("bitter/jnibridge/JNIBridge");
    jb_cl->Hook(env, "newInterfaceProxy", +[](jlong, std::shared_ptr<jnivm::Array<jnivm::Class>>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });
    jb_cl->Hook(env, "disableInterfaceProxy", +[](std::shared_ptr<jnivm::Object>) {});

    auto www_cl = env->GetClass("com/unity3d/player/WWW");
    www_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jint, std::shared_ptr<jnivm::String>,
                                     std::shared_ptr<jnivm::Array<jbyte>>,
                                     std::shared_ptr<JavaMap>) -> std::shared_ptr<JavaWWW> {
        return make_jobj<JavaWWW>(e, "com/unity3d/player/WWW");
    });
    www_cl->Hook(env, "start", &JavaWWW::start);
    www_cl->Hook(env, "join", &JavaWWW::join);
    www_cl->Hook(env, "isAlive", &JavaWWW::isAlive);

    auto uwr_cl = env->GetClass("com/unity3d/player/UnityWebRequest");
    uwr_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jlong, std::shared_ptr<jnivm::String>,
                                     std::shared_ptr<JavaMap>,
                                     std::shared_ptr<jnivm::String>) -> std::shared_ptr<JavaUnityWebRequest> {
        return make_jobj<JavaUnityWebRequest>(e, "com/unity3d/player/UnityWebRequest");
    });
    uwr_cl->Hook(env, "run", &JavaUnityWebRequest::run);

    auto fmod_cl = env->GetClass("org/fmod/FMODAudioDevice");
    fmod_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaFMODAudioDevice>(e, "org/fmod/FMODAudioDevice"); });
    fmod_cl->Hook(env, "start", &JavaFMODAudioDevice::start);
    fmod_cl->Hook(env, "stop", &JavaFMODAudioDevice::stop);
    fmod_cl->Hook(env, "close", &JavaFMODAudioDevice::close);
    fmod_cl->Hook(env, "isRunning", &JavaFMODAudioDevice::isRunning);
    fmod_cl->Hook(env, "startAudioRecord", &JavaFMODAudioDevice::startAudioRecord);
    fmod_cl->Hook(env, "stopAudioRecord", &JavaFMODAudioDevice::stopAudioRecord);
}

std::shared_ptr<jnivm::Object> talos_jni_get_unity_player(void) {
    return m2_get_unity_player_obj();
}
